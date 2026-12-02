// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "tasks/Task.h"

class MinecraftInstance;

/// Runs before any download of a launch. Stops early, with one clear message, when the drive that
/// holds the launcher's data (assets, libraries) or the instance is practically full, instead of
/// letting hundreds of asset downloads fail one by one with a "network error".
class DiskSpaceTask : public Task {
    Q_OBJECT
   public:
    explicit DiskSpaceTask(MinecraftInstance* inst);
    ~DiskSpaceTask() override = default;

    void executeTask() override;

    /// Below this the launch is stopped (assets + libraries + natives need far more).
    static constexpr qint64 HardLimitMiB = 300;
    /// Below this a warning is only written to the log.
    static constexpr qint64 SoftLimitMiB = 1500;

   private:
    MinecraftInstance* m_inst;
};
