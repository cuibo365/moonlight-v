#pragma once

#include <QObject>
#include <QString>

class ComputerManager;
class Session;
class StreamingPreferences;

namespace CliStartStream
{
class Launcher;
}

namespace HeadlessStream
{

// 无界面串流宿主：stream 命令的唯一实现，不经过任何 QML（主窗口、加载页都没有），
// 直接驱动 CliStartStream::Launcher 和 Session。本类不创建任何 Qt 窗口，
// 串流窗口由 Session::createStreamWindowEarly() 在连接开始前建好（见 session.cpp）。
//
// 与 GUI 路径的差异全部来自 Session::initialize(nullptr)：
//   - 不做 veil 黑幕 pump（session.cpp 里 k_StreamEnterVeilMs 那段只在有 Qt 窗口时跑）
//   - 不计算串流窗口的初始几何、不隐藏主窗口
//   - 串流窗口直接按目标尺寸创建，没有“从小窗口变大”的过程
//   - 窗口提前创建：握手期间就可见，标题栏显示“正在连接…”，首帧上屏时恢复常规标题
//
// 退出码：0 正常结束，1 会话初始化失败，2 找不到主机/应用或未配对，3 会话内错误。
//
// stderr 协议（给自动化调用方，比如 easy-remote 客户端）：本程序是 GUI 子系统，
// Qt/SDL 日志全部落文件，控制台拿不到任何东西，所以关键节点额外往 stderr 写两行
// 纯文本，一行一个事件：
//   STREAM_STARTING                      握手已通过，进入串流阶段（可认为启动成功）
//   STREAM_FAIL reason=<标签> text=<原因>  启动阶段失败，随后以退出码 2 结束
// reason 取值见 `CliStartStream::Failure` 的标签映射（headlessstream.cpp）。
class Host : public QObject
{
    Q_OBJECT

public:
    explicit Host(const QString &computer, const QString &app,
                  StreamingPreferences *preferences, QObject *parent = nullptr);
    ~Host() override;

    void start();

private:
    void onSessionCreated(const QString &appName, Session *session);
    void onLaunchFailed(const QString &message);
    void onAppQuitRequired(const QString &appName);
    void finish(int exitCode);

    QString m_ComputerName;
    QString m_AppName;
    StreamingPreferences *m_Preferences;
    ComputerManager *m_ComputerManager;
    CliStartStream::Launcher *m_Launcher;
    Session *m_Session;
    bool m_HadError;
    bool m_Finished;
};

}
