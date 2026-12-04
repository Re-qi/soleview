#pragma once

// #50：删除文件异步化。后台执行回收站/永久删除，GUI 线程只收结果。
//
// 线程契约：moveToTrash / removePermanently 只在 QtConcurrent 工作线程调用；
// 内部自行 CoInitializeEx(COINIT_APARTMENTTHREADED) / CoUninitialize()。
// 失败时**绝不**擅自降级为永久删除——是否永久删由 GUI 线程弹窗、用户明确选择。
//
// SOLEVIEW_TRASH_TEST_DELAY_MS（只读 env，仅后台路径生效）用于确定性模拟
// OneDrive/SMB 高延迟；不进设置页、不写盘。
//
// 测试硬拦截（只读 env，全部在 backend 之前返回，绝不调用 Shell/回收站/永久删除）：
//   SOLEVIEW_TRASH_DRYRUN=1        总开关；未同时指定成功时按失败返回
//   SOLEVIEW_TRASH_TEST_FAIL=1     仅失败（既有钩子）
//   SOLEVIEW_TRASH_TEST_OK=1       模拟成功（验证删除完成回调，不落盘）
//   SOLEVIEW_TRASH_TEST_LOG=<path> 追加记录实际尝试删除的路径

#include <QString>

struct TrashResult
{
    bool ok = false;
    QString error;
};

namespace AsyncTrash {

// 后台：移入回收站。返回 ok=false 时 error 写失败原因。
TrashResult moveToTrash(const QString &path);
// 后台：永久删除（仅用户明确确认后调用）。
TrashResult removePermanently(const QString &path);

// 纯函数：提示文案映射（单测覆盖，不依赖 COM / 真实回收站）。
QString trashFailurePrompt(const QString &fileName);
QString permanentDeletedToast(const QString &fileName);
QString cancelledToast();
QString busyToast();
QString permanentFailedToast(const QString &error);

// 纯函数：测试延迟（ms），clamp 0..60000。
int testDelayMs();

// 删除完成后是否前进一张。异步期间用户可能已手动翻图，同步时代
// 「删完必 onNext」的前提不再成立，必须由路径 + 导航代次双条件判定。
enum class DeleteAdvance { Advance, Keep, Clear };
DeleteAdvance shouldAdvanceAfterDelete(const QString &deletedPath,
                                       const QString &currentPath,
                                       quint64 navGenAtDelete, quint64 navGenNow,
                                       int dirCount);

// 纯状态机：防重复 Delete。begin() 成功才允许发起删除，end() 在所有出口复位。
class DeletePending
{
public:
    bool active() const { return m_active; }
    bool begin()
    {
        if (m_active) {
            return false;
        }
        m_active = true;
        return true;
    }
    void end() { m_active = false; }

private:
    bool m_active = false;
};

} // namespace AsyncTrash
