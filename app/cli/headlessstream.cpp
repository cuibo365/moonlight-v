#include "headlessstream.h"
#include "startstream.h"

#include "backend/computermanager.h"
#include "streaming/session.h"

#include <QCoreApplication>
#include <QDebug>
#include <QTimer>

#include <cstdio>

namespace HeadlessStream
{

namespace {

/// 失败分类 → 机器可读标签（ASCII，写进 stderr 的 `reason=` 字段）。
const char *failureReasonTag(CliStartStream::Failure failure)
{
    switch (failure) {
    case CliStartStream::Failure::NotPaired:
        return "not_paired";
    case CliStartStream::Failure::ConnectTimeout:
        return "connect_timeout";
    case CliStartStream::Failure::AppNotFound:
        return "app_not_found";
    case CliStartStream::Failure::QuitFailed:
        return "quit_failed";
    case CliStartStream::Failure::None:
        break;
    }
    return "unknown";
}

}

Host::Host(const QString &computer, const QString &app,
           StreamingPreferences *preferences, QObject *parent)
    : QObject(parent),
      m_ComputerName(computer),
      m_AppName(app),
      m_Preferences(preferences),
      m_ComputerManager(nullptr),
      m_Launcher(nullptr),
      m_Session(nullptr),
      m_HadError(false),
      m_Finished(false)
{
}

Host::~Host()
{
    // ComputerManager 不接受 parent，由本类持有
    delete m_ComputerManager;
}

void Host::start()
{
    m_ComputerManager = new ComputerManager(m_Preferences);
    m_Launcher = new CliStartStream::Launcher(m_ComputerName, m_AppName, m_Preferences, this);

    connect(m_Launcher, &CliStartStream::Launcher::searchingComputer, this, [this] {
        qInfo().noquote() << "[stream] 正在连接主机" << m_ComputerName;
    });
    connect(m_Launcher, &CliStartStream::Launcher::searchingApp, this, [] {
        qInfo().noquote() << "[stream] 正在获取应用列表";
    });
    connect(m_Launcher, &CliStartStream::Launcher::sessionCreated,
            this, &Host::onSessionCreated);
    connect(m_Launcher, &CliStartStream::Launcher::failed, this, &Host::onLaunchFailed);
    connect(m_Launcher, &CliStartStream::Launcher::appQuitRequired,
            this, &Host::onAppQuitRequired);

    m_Launcher->execute(m_ComputerManager);
}

void Host::onAppQuitRequired(const QString &appName)
{
    // 无界面时没有人能点确认框，按产品语义直接接管：退掉主机上正在运行的应用后继续。
    qInfo().noquote() << "[stream] 主机上正在运行" << appName << "，自动退出该应用后继续串流";
    m_Launcher->quitRunningApp();
}

void Host::onSessionCreated(const QString &appName, Session *session)
{
    m_Session = session;

    connect(session, &Session::stageStarting, this, [](const QString &stage) {
        qInfo().noquote() << "[stream] 阶段:" << stage;
    });

    // 会话内部的失败不要立刻退出：Session 会自己走 DeferredSessionCleanupTask，
    // 清理完成后才有 readyForDeletion。提前 exit 会把 SDL/解码器留在半初始化状态。
    connect(session, &Session::stageFailed, this,
            [this](const QString &stage, int errorCode, const QString &failingPorts) {
        m_HadError = true;
        qCritical().noquote() << "[stream] 阶段失败:" << stage
                              << "错误码" << errorCode
                              << (failingPorts.isEmpty()
                                      ? QStringLiteral("")
                                      : QStringLiteral("端口 ") + failingPorts);
    });
    connect(session, &Session::displayLaunchError, this, [this](const QString &text) {
        m_HadError = true;
        qCritical().noquote() << "[stream] 会话错误:" << text;
    });
    connect(session, &Session::sessionFinished, this, [](int portTestResult) {
        qInfo() << "[stream] 串流结束，端口测试结果" << portTestResult;
    });
    connect(session, &Session::readyForDeletion, this, [this, session] {
        session->deleteLater();
        finish(m_HadError ? 3 : 0);
    });

    qInfo().noquote() << "[stream] 会话已创建，应用:" << appName;

    // nullptr 表示不挂 Qt 窗口：串流窗口与它的一切几何都交给 SDL。
    // 第二个参数 decoderLimit 是「跟随屏幕分辨率」时的解码器上限；无界面路径
    // 固定分辨率启动（cliResolutionOverride 使 followsScreenResolutionForLaunch
    // 恒为 false），该上限不会被使用，传空 QSize 即明确「无约束」。
    if (!session->initialize(nullptr, QSize())) {
        qCritical().noquote() << "[stream] 会话初始化失败";
        // 同样给自动化调用方一行：init_failed 不属于「未配对」，
        // 调用方只弹提示、不应把按钮退回「配对」。
        fprintf(stderr, "STREAM_FAIL reason=init_failed text=%s\n",
                QObject::tr("会话初始化失败").toUtf8().constData());
        fflush(stderr);
        finish(1);
        return;
    }

    session->start();

    // 走到这里说明握手已经过了（initialize 里建立了 RTSP / 控制通道），
    // 再往后失败都属于串流过程中的问题，不再可能是「没配对 / 连不上」。
    // 给拉起本进程的自动化调用方一个提前返回的信号：它收到这行就可以认为
    // 启动成功了，不必干等观察窗口。
    fprintf(stderr, "STREAM_STARTING\n");
    fflush(stderr);
}

void Host::onLaunchFailed(const QString &message)
{
    qCritical().noquote() << "[stream] 启动失败:" << message;

    // 这一行不是给人看的，是给拉起本进程的自动化调用方（easy-remote 客户端）的。
    // 本程序是 /SUBSYSTEM:WINDOWS，没有控制台；Qt 日志被 qtLogToDiskHandler
    // 全部重定向到文件，SDL 日志同理。父进程唯一能拿到的是它自己建的 stderr
    // 管道，所以失败原因必须在这里显式写一行：
    //   STREAM_FAIL reason=<ascii 标签> text=<本地化后的原因>
    // 注意不要用 qCritical/QTextStream，那些都进不了 stderr。
    const char *reason = failureReasonTag(m_Launcher != nullptr
                                              ? m_Launcher->lastFailure()
                                              : CliStartStream::Failure::None);
    fprintf(stderr, "STREAM_FAIL reason=%s text=%s\n", reason, message.toUtf8().constData());
    fflush(stderr);

    finish(2);
}

void Host::finish(int exitCode)
{
    if (m_Finished) {
        return;
    }
    m_Finished = true;

    // 经由事件循环退出，避免在 app.exec() 尚未开始时调用 exit()（Qt 会忽略并卡住）。
    QTimer::singleShot(0, qApp, [exitCode] {
        QCoreApplication::exit(exitCode);
    });
}

}
