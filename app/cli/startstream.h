#pragma once

#include <QObject>
#include <QVariant>

class ComputerManager;
class NvComputer;
class Session;
class StreamingPreferences;

namespace CliStartStream
{

/// 失败原因分类。
///
/// `failed(QString)` 里只有给人看的文案，自动化调用方（easy-remote 客户端）
/// 需要能区分具体原因，所以在发射信号前把分类记下来，用 [`Launcher::lastFailure`]
/// 读。加分类时不要改 `failed` 的签名——QML 那边按旧签名连的信号。
enum class Failure {
    None,
    /// 本机证书没被对端接受（未配对，或对端抹掉了配对）。
    NotPaired,
    /// 30 秒内没在设备列表里发现该主机（离线 / 地址错 / 端口不通）。
    ConnectTimeout,
    /// 主机在，但应用列表里没有这个名字。
    AppNotFound,
    /// 主机上有别的应用在跑，且退出它失败。
    QuitFailed,
};

class Event;
class LauncherPrivate;

class Launcher : public QObject
{
    Q_OBJECT
    Q_DECLARE_PRIVATE_D(m_DPtr, Launcher)

public:
    explicit Launcher(QString computer, QString app,
                      StreamingPreferences* preferences,
                      QObject *parent = nullptr);
    ~Launcher();
    Q_INVOKABLE void execute(ComputerManager *manager);
    Q_INVOKABLE void quitRunningApp();
    Q_INVOKABLE bool isExecuted() const;

    /// 最近一次 `failed()` 的原因分类；成功路径上保持 `Failure::None`。
    Failure lastFailure() const;

signals:
    void searchingComputer();
    void searchingApp();
    void sessionCreated(QString appName, Session *session);
    void failed(QString text);
    void appQuitRequired(QString appName);

private slots:
    void onComputerFound(NvComputer *computer);
    void onComputerUpdated(NvComputer *computer);
    void onTimeout();
    void onQuitAppCompleted(QVariant error);

private:
    QScopedPointer<LauncherPrivate> m_DPtr;
};

}
