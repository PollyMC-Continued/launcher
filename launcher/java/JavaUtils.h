/* Copyright 2026 PollyMC-Continued Contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <QProcess>
#include <QStringList>
#include "java/JavaInstall.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

QString stripVariableEntries(QString name, QString target, QString remove);
QProcessEnvironment CleanEnviroment();
QStringList envToStringList(const QProcessEnvironment& env);
QStringList getMinecraftJavaBundle();
QStringList getPollyMCJavaBundle();

namespace WinGpuPreference {
// Writes "GpuPreference=2;" (High performance) for exePath under
// HKCU\Software\Microsoft\DirectX\UserGpuPreferences so Windows runs that
// binary on the high-performance GPU. Returns true on success.
// No-op returning true on non-Windows platforms. Fail-open: callers must
// launch anyway when this returns false.
bool setHighPerformance(const QString& exePath);

// Removes the GPU preference value for exePath, restoring the OS default
// (never writes "GpuPreference=0;"). Returns true on success.
// No-op returning true on non-Windows platforms.
bool clearPreference(const QString& exePath);
}

class JavaUtils : public QObject {
    Q_OBJECT
   public:
    JavaUtils();

    JavaInstallPtr MakeJavaPtr(QString path, QString id = "unknown", QString arch = "unknown");
    QList<QString> FindJavaPaths();
    JavaInstallPtr GetDefaultJava();

#ifdef Q_OS_WIN
    QList<JavaInstallPtr> FindJavaFromRegistryKey(DWORD keyType, QString keyName, QString keyJavaDir, QString subkeySuffix = "");
#endif

    static QString getJavaCheckPath();
    static const QString javaExecutable;
};
