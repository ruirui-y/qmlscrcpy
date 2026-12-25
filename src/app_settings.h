#pragma once

#include <QObject>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QVariantMap>

// 两个 INI，职责分开：
//   config.ini  用户手改（日志级别、采集参数），程序只读，注释不会被 QSettings 破坏
//   window.ini  程序自己写（窗口位置尺寸），没有注释，随便重写
// 都用 QSettings 的 IniFormat + 显式路径：不传组织名/应用名时它默认走注册表，这里刻意避开。
class AppSettings : public QObject
{
    Q_OBJECT

public:
    explicit AppSettings(QObject *parent = nullptr);

    QString ConfigPath() const;                                                                 // config.ini 路径，打日志用
    QString WindowPath() const;                                                                 // window.ini 路径，打日志用

    // [log] 段
    QString LogLevelText() const;                                                               // debug / info / warning / critical
    bool LogToFile() const;
    int LogKeepDays() const;

    // [input] 段：滚轮模式，window.ini 里选过的优先，其次 config.ini 的默认值
    QString WheelMode() const;
    void SetWheelMode(const QString &mode);
    // [input] 段：剪贴板
    bool ClipboardAutoSync() const;                                                             // 电脑剪贴板一变就推到设备

    // [update] 段：版本检查用的 latest.json 地址（留空用内置源列表）
    QString UpdateUrl() const;

    // [transfer] 段：拖文件上传到设备哪个目录
    QString UploadDir() const;
    void SetUploadDir(const QString &dir);

    // [keys] 段：窗口快捷键，name 取 back / home / screenshot / fullscreen
    QString Shortcut(const QString &name) const;
    void SetShortcut(const QString &name, const QString &sequence);

    // [ui] 段：老板键
    QString BossKeyText() const;                                                                // 例如 Ctrl+Alt+B，界面里改过的优先
    void SetBossKeyText(const QString &text);                                                   // 界面里改的写 window.ini

    // [ui] 段：控制台窗口要不要显示
    bool ShowConsole() const;
    void SetShowConsole(bool show);

    int DragPixels() const;                                                                     // 滑动模式下一格滚轮手指移动多少像素，window.ini 里调过的优先
    void SetDragPixels(int pixels);
    bool DecodeHardware() const;                                                                // 是否走 GPU 硬解
    void SetDecodeHardware(bool hardware);                                                      // 界面切换硬解/软解
    int DecodeThreads() const;                                                                  // 软解线程数（1~8）
    void SetDecodeThreads(int threads);                                                         // 界面调整软解线程数
    int ClickerInterval() const;                                                                // 连点间隔毫秒，0 = 关闭
    void SetClickerInterval(int ms);
    double DragScale() const;                                                                   // 左键拖拽倍率：鼠标拖 1 像素手指走多少像素
    QString PinchModifier() const;                                                              // 捏合修饰键：ctrl / alt / shift / ctrl_alt / none
    void SetPinchModifier(const QString &modifier);
    void SetDragScale(double scale);

    // [device] 段：上次连上的设备，启动时优先自动连它
    QString LastSerial() const;
    void SetLastSerial(const QString &serial);

    // [audio] 段：音频转发（实验）
    bool AudioEnabled() const;
    void SetAudioEnabled(bool enabled);
    int AudioBitRate() const;

    // [video] 段
    int VideoMaxSize() const;                                                                   // 长边上限，0 = 设备原生分辨率
    int QueueDepth() const;                                                                     // 待上屏队列深度，0 = 只留最新一帧
    void SetQueueDepth(int depth);                                                              // 界面里改队列深度，立即生效
    void SetVideoMaxSize(int max_size);                                                         // 界面里改分辨率，下次连接生效
    // 有线和无线各一套画质参数：serial 带冒号（IP:端口）算无线
    static QString VideoProfile(const QString &serial);
    bool DirectVideo() const;
    int VideoPacingMs() const;
    Q_INVOKABLE bool TestWindowRight() const;
    Q_INVOKABLE QVariantMap TestWindowScreenGeometry() const;
    int VideoBitRate(const QString &profile = QString()) const;
    int VideoMaxFps(const QString &profile = QString()) const;                                  // 0 = 不限帧（跟着屏幕刷新走）
    void SetVideoBitRate(int bit_rate, const QString &profile = QString());                     // 界面里调过的码率写 window.ini
    void SetVideoMaxFps(int max_fps, const QString &profile = QString());                       // 界面里调过的帧率写 window.ini

    // [video_window] 段：窗口尺寸，QML 直接调
    Q_INVOKABLE QRect VideoGeometry(const QString &key) const;
    Q_INVOKABLE void SaveVideoGeometry(const QString &key, int x, int y, int width, int height);
    Q_INVOKABLE void ResetVideoGeometry(const QString &key);                                    // 删掉某个姿势的尺寸记录，恢复默认值
    Q_INVOKABLE bool ResetAllConfig();                                                          // 清空 window.ini 并删掉 config.ini，重启后回到出厂状态

    // [video_pos] 段：窗口位置
    Q_INVOKABLE QPoint VideoPosition(const QString &key) const;
    Q_INVOKABLE void SaveVideoPosition(const QString &key, int x, int y);
    Q_INVOKABLE void SaveVideoStateAsync(const QString &pos_key, int x, int y,
                                         const QString &geom_key, int width, int height);       // 后台线程落盘，不卡 UI

private:
    // 所有配置读写只有这五个入口：键名合法性、默认值、类型解析、范围钳制都在这里管
    QString GetText(const char *key) const;
    int GetInt(const char *key) const;
    double GetDouble(const char *key) const;
    bool GetBool(const char *key) const;
    void SetValue(const char *key, const QVariant &value);

    void EnsureDefaultWindow();                                                                 // 第一次运行写一份模板，免得用户对着空文件猜
    void RenderConfigFile();                                                                    // 按 settings_schema.h 重写整份 config.ini，注释与键始终齐全
};
