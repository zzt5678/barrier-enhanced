/*
 * barrier -- mouse and keyboard sharing utility
 * Copyright (C) 2026 OpenAI
 *
 * This package is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * found in the file LICENSE that should have accompanied this file.
 */

#include "WindowLifecyclePolicy.h"
#include "../../lib/common/CoreRestartPolicy.h"

namespace WindowLifecyclePolicy {
bool waitForLocalAddress(const QString& configured, const QList<QHostAddress>& local)
{
    // Leave names, wildcard binds, special addresses and parse errors to the core.
    // Loopback aliases (e.g. Linux 127/8) need not appear in the address list.
    const QHostAddress target(configured);
    if (target.isNull() || target.isLoopback() || target.isMulticast() ||
        target == QHostAddress::AnyIPv4 || target == QHostAddress::AnyIPv6 ||
        target == QHostAddress::Broadcast || target.isLinkLocal() ||
        !target.scopeId().isEmpty() || local.isEmpty()) {
        return false;
    }
    for (const auto& addr : local) {
        if (addr.isEqual(target, QHostAddress::ConvertV4MappedToIPv4))
            return false;
    }
    return true;
}

bool shouldRestartCore(bool expectedRunning, int exitCode)
{
    return expectedRunning && !barrier::coreExitRequiresCorrection(exitCode);
}

CloseAction closeAction(bool explicitQuitRequested, bool trayAvailable)
{
    if (explicitQuitRequested) {
        return CloseAction::Quit;
    }
    return trayAvailable ? CloseAction::Hide : CloseAction::Minimize;
}

bool shouldHideOnMinimize(Qt::WindowStates state, bool minimizeToTray,
                          bool trayAvailable)
{
    return minimizeToTray && trayAvailable &&
        state.testFlag(Qt::WindowMinimized);
}

bool canCompleteExplicitQuit(bool serviceMode, bool stopAcknowledged)
{
    return !serviceMode || stopAcknowledged;
}

} // namespace WindowLifecyclePolicy
