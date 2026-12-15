/*
 * barrier -- mouse and keyboard sharing utility
 * Copyright (C) 2026 OpenAI
 *
 * This package is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * found in the file LICENSE that should have accompanied this file.
 */

#include "../src/WindowLifecyclePolicy.h"

#include <gtest/gtest.h>
#include "../../lib/common/common.h"

TEST(WindowLifecyclePolicyTests, missingLocalAddressBecomesReadyWithoutChangingTheBindTarget)
{
    using WindowLifecyclePolicy::waitForLocalAddress;
    QList<QHostAddress> local{QHostAddress(QHostAddress::LocalHost), QHostAddress("192.0.2.3")};
    EXPECT_TRUE(waitForLocalAddress("100.64.0.12", local));
    EXPECT_TRUE(waitForLocalAddress("2001:db8::2", local));
    local.append(QHostAddress("100.64.0.12"));
    local.append(QHostAddress("2001:db8::2"));
    EXPECT_FALSE(waitForLocalAddress("100.64.0.12", local));
    EXPECT_FALSE(waitForLocalAddress("::ffff:100.64.0.12", local));
    EXPECT_FALSE(waitForLocalAddress("2001:0db8::2", local));
    local.removeAt(2);
    EXPECT_TRUE(waitForLocalAddress("100.64.0.12", local));
}

TEST(WindowLifecyclePolicyTests, preservesCoreResolutionAndWildcardBehavior)
{
    using WindowLifecyclePolicy::waitForLocalAddress;
    const QList<QHostAddress> local{QHostAddress(QHostAddress::LocalHost)};
    for (const auto* target : {"", "0.0.0.0", "::", "::1", "127.0.0.2", "host.local",
                               "bad config", "fe80::1%en0", "255.255.255.255", "224.0.0.1"}) {
        EXPECT_FALSE(waitForLocalAddress(target, local)) << target;
    }
    EXPECT_FALSE(waitForLocalAddress("192.0.2.91", {}));
}

TEST(WindowLifecyclePolicyTests, nativeInputFailureStaysStoppedUntilExplicitStart)
{
    EXPECT_FALSE(WindowLifecyclePolicy::shouldRestartCore(true, kExitInputUnavailable));
    EXPECT_FALSE(WindowLifecyclePolicy::shouldRestartCore(false, kExitInputUnavailable));
    EXPECT_TRUE(WindowLifecyclePolicy::shouldRestartCore(true, kExitFailed));
}

TEST(WindowLifecyclePolicyTests, permanentPeerMismatchStopsRestartButTransientExitRetries)
{
    EXPECT_FALSE(WindowLifecyclePolicy::shouldRestartCore(true, kExitIncompatible));
    EXPECT_TRUE(WindowLifecyclePolicy::shouldRestartCore(true, kExitFailed));
    EXPECT_TRUE(WindowLifecyclePolicy::shouldRestartCore(true, kExitSuccess));
    EXPECT_FALSE(WindowLifecyclePolicy::shouldRestartCore(false, kExitFailed));
}

TEST(WindowLifecyclePolicyTests, onlyExplicitQuitMayCloseTheApplication)
{
    EXPECT_EQ(WindowLifecyclePolicy::CloseAction::Quit,
              WindowLifecyclePolicy::closeAction(true, true));
    EXPECT_EQ(WindowLifecyclePolicy::CloseAction::Quit,
              WindowLifecyclePolicy::closeAction(true, false));
}

TEST(WindowLifecyclePolicyTests, implicitCloseKeepsTheCoreAlive)
{
    EXPECT_EQ(WindowLifecyclePolicy::CloseAction::Hide,
              WindowLifecyclePolicy::closeAction(false, true));
    EXPECT_EQ(WindowLifecyclePolicy::CloseAction::Minimize,
              WindowLifecyclePolicy::closeAction(false, false));
}

TEST(WindowLifecyclePolicyTests, combinedWindowStateStillCountsAsMinimized)
{
    const Qt::WindowStates minimizedState =
        Qt::WindowMinimized | Qt::WindowActive;

    EXPECT_TRUE(WindowLifecyclePolicy::shouldHideOnMinimize(
        minimizedState, true, true));
    EXPECT_FALSE(WindowLifecyclePolicy::shouldHideOnMinimize(
        minimizedState, false, true));
    EXPECT_FALSE(WindowLifecyclePolicy::shouldHideOnMinimize(
        minimizedState, true, false));
    EXPECT_FALSE(WindowLifecyclePolicy::shouldHideOnMinimize(
        Qt::WindowActive, true, true));
}

TEST(WindowLifecyclePolicyTests, serviceQuitRequiresMatchingStopAcknowledgement)
{
    EXPECT_TRUE(WindowLifecyclePolicy::canCompleteExplicitQuit(false, false));
    EXPECT_TRUE(WindowLifecyclePolicy::canCompleteExplicitQuit(false, true));
    EXPECT_FALSE(WindowLifecyclePolicy::canCompleteExplicitQuit(true, false));
    EXPECT_TRUE(WindowLifecyclePolicy::canCompleteExplicitQuit(true, true));
}
