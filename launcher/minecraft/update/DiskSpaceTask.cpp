// SPDX-License-Identifier: GPL-3.0-only

#include "DiskSpaceTask.h"

#include <QDebug>
#include <QDir>
#include <QSet>

#include "FileSystem.h"
#include "minecraft/MinecraftInstance.h"

DiskSpaceTask::DiskSpaceTask(MinecraftInstance* inst) : m_inst(inst) {}

void DiskSpaceTask::executeTask()
{
    setStatus(tr("Checking free disk space..."));

    // Assets and libraries live in the launcher's data folder (the working directory, the same
    // relative "assets/" the asset code uses); the instance may sit on another drive.
    const QStringList paths = { QDir(QStringLiteral("assets/")).absolutePath(), m_inst->gameRoot() };

    QSet<QString> seenRoots;
    for (const auto& path : paths) {
        const auto info = FS::statFS(path);
        if (info.bytesTotal <= 0 || info.bytesAvailable < 0 || seenRoots.contains(info.rootPath))
            continue;  // unknown volume (network share, odd mount) or already checked
        seenRoots.insert(info.rootPath);

        const qint64 freeMiB = info.bytesAvailable / (1024 * 1024);
        const QString drive = QDir::toNativeSeparators(info.rootPath);

        if (freeMiB < HardLimitMiB) {
            // Keep the wording stable and in English: FriendlyError::categorize() matches on it.
            emitFailed(tr("Not enough disk space on %1: only %2 MiB are free, but the game needs more than that to download its "
                          "files.\nFree up some space on that drive (or move the launcher data folder to a bigger one) and "
                          "launch again.")
                           .arg(drive)
                           .arg(freeMiB));
            return;
        }
        if (freeMiB < SoftLimitMiB) {
            qWarning() << "Low disk space on" << drive << "-" << freeMiB << "MiB free";
        }
    }
    emitSucceeded();
}
