package qsc.direct;

import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.Process;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Arrays;
import javax.net.ssl.SSLSocket;

/** 只在验证两端身份后启动原版 scrcpy-server。所有通道在同一进程内结束。 */
public final class VideoBridge {
    private static void copy(InputStream in, OutputStream out) throws IOException {
        byte[] buffer = new byte[32768];
        for (int count; (count = in.read(buffer)) != -1; ) {
            out.write(buffer, 0, count);
        }
    }

    private static void relay(InputStream in, OutputStream out, boolean video) {
        new Thread(() -> {
            try {
                copy(in, out);
            } catch (IOException ignored) {
                // 关闭投屏时 TCP 和本地套接字都可能先断开。
            } finally {
                try { in.close(); } catch (IOException ignored) { }
                try { out.close(); } catch (IOException ignored) { }
            }
        }, video ? "qsc-video" : "qsc-adb").start();
    }

    private static LocalSocket next(LocalServerSocket local) throws IOException {
        LocalSocket peer = local.accept();
        if (peer.getPeerCredentials().getPid() != Process.myPid()) {
            peer.close();
            throw new IOException("unexpected local peer");
        }
        return peer;
    }

    private static void auxiliary(LocalServerSocket local, String tunnel, boolean duplex) throws IOException {
        LocalSocket source = next(local);
        LocalSocket adb = new LocalSocket();
        adb.connect(new LocalSocketAddress(tunnel));
        if (duplex) relay(adb.getInputStream(), source.getOutputStream(), false);
        relay(source.getInputStream(), adb.getOutputStream(), false);
    }

    private static void route(LocalServerSocket listener, String name, SSLSocket video, boolean audio, boolean control) {
        try (LocalServerSocket local = listener) {
            LocalSocket source = next(local);
            relay(source.getInputStream(), video.getOutputStream(), true);
            if (audio) auxiliary(local, name + "_adb", false);
            if (control) auxiliary(local, name + "_adb", true);
        } catch (IOException e) {
            System.err.println("qsc route: " + e.getMessage());
            try { video.close(); } catch (IOException ignored) { }
        }
    }

    public static void main(String[] args) {
        try {
            String[] options = Arrays.copyOfRange(args, 3, args.length);
            boolean audio = Arrays.asList(options).contains("audio=true");
            boolean control = !Arrays.asList(options).contains("control=false");
            try (SSLSocket video = SessionTls.accept(args[0], args[1])) {
                LocalServerSocket listener = new LocalServerSocket(args[2]);
                new Thread(() -> route(listener, args[2], video, audio, control), "qsc-route").start();
                Class.forName("com.genymobile.scrcpy.Server").getMethod("main", String[].class)
                        .invoke(null, (Object) options);
            }
        } catch (Throwable e) {
            System.err.println("qsc bridge: " + e);
        }
        System.exit(1);
    }
}
