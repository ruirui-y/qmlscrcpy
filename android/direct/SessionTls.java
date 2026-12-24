package qsc.direct;

import android.util.Base64;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.IOException;
import java.net.InetAddress;
import java.security.KeyPair;
import java.security.KeyPairGenerator;
import java.security.KeyStore;
import java.security.MessageDigest;
import java.security.Signature;
import java.security.cert.Certificate;
import java.security.cert.CertificateFactory;
import java.security.spec.ECGenParameterSpec;
import java.util.Arrays;

import javax.net.ssl.KeyManagerFactory;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLServerSocket;
import javax.net.ssl.SSLSocket;
import javax.security.auth.x500.X500Principal;

/** 每次启动独立密钥。ADB 传递服务端证书指纹和客户端凭据的摘要，不传私钥或凭据原文。 */
final class SessionTls {
    // app_process 没有 AndroidKeyStore 提供者。仅组装固定的 X.509 v1 证书结构，
    // 公钥编码、签名、证书解析和 TLS 均交给系统安全提供者。
    private static byte[] der(int tag, byte[]... fields) {
        int size = 0;
        for (byte[] field : fields) size += field.length;
        if (size > 65535) throw new IllegalArgumentException();
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        bytes.write(tag);
        if (size > 255) {
            bytes.write(0x82);
            bytes.write(size >> 8);
        } else if (size >= 128) {
            bytes.write(0x81);
        }
        bytes.write(size);
        for (byte[] field : fields) bytes.write(field, 0, field.length);
        return bytes.toByteArray();
    }

    private static Certificate certificate(KeyPair pair) throws Exception {
        byte[] name = new X500Principal("CN=QmlScrcpy").getEncoded();
        // ecdsa-with-SHA256 (1.2.840.10045.4.3.2)
        byte[] algorithm = der(0x30, der(6, new byte[]{42, -122, 72, -50, 61, 4, 3, 2}));
        byte[] dates = der(0x30, der(23, "200101000000Z".getBytes("US-ASCII")),
                                 der(23, "491231235959Z".getBytes("US-ASCII")));
        byte[] body = der(0x30, der(2, new byte[]{1}), algorithm, name, dates, name, pair.getPublic().getEncoded());
        Signature signature = Signature.getInstance("SHA256withECDSA");
        signature.initSign(pair.getPrivate());
        signature.update(body);
        byte[] encoded = der(0x30, body, algorithm, der(3, new byte[]{0}, signature.sign()));
        return CertificateFactory.getInstance("X.509").generateCertificate(new ByteArrayInputStream(encoded));
    }

    static SSLSocket accept(String host, String expected) throws Exception {
        KeyPairGenerator generator = KeyPairGenerator.getInstance("EC");
        generator.initialize(new ECGenParameterSpec("secp256r1"));
        KeyPair pair = generator.generateKeyPair();
        Certificate cert = certificate(pair);
        KeyStore store = KeyStore.getInstance(KeyStore.getDefaultType());
        store.load(null, null);
        char[] password = new char[0];
        store.setKeyEntry("session", pair.getPrivate(), password, new Certificate[]{cert});
        KeyManagerFactory factory = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm());
        factory.init(store, password);
        SSLContext context = SSLContext.getInstance("TLS");
        context.init(factory.getKeyManagers(), null, null);
        MessageDigest sha = MessageDigest.getInstance("SHA-256");
        SSLSocket socket;
        try (SSLServerSocket server = (SSLServerSocket) context.getServerSocketFactory()
                .createServerSocket(0, 1, InetAddress.getByName(host))) {
            server.setEnabledProtocols(new String[]{"TLSv1.2"});
            server.setSoTimeout(4000);
            String pin = Base64.encodeToString(sha.digest(cert.getEncoded()), Base64.NO_WRAP);
            System.out.println("QSC1 " + server.getLocalPort() + " " + pin);
            System.out.flush();
            socket = (SSLSocket) server.accept();
        }
        try {
            socket.setTcpNoDelay(true);
            socket.setSoTimeout(3000);
            socket.startHandshake();
            byte[] proof = new byte[32];
            new DataInputStream(socket.getInputStream()).readFully(proof);
            byte[] actual = sha.digest(proof);
            Arrays.fill(proof, (byte) 0);
            if (!MessageDigest.isEqual(actual, Base64.decode(expected, Base64.DEFAULT))) {
                throw new IOException("client authentication failed");
            }
            socket.setSoTimeout(0);
            return socket;
        } catch (Exception e) {
            socket.close();
            throw e;
        }
    }
}
