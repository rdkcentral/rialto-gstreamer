/*
 * Copyright (C) 2026 Sky UK
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "OutputProtectionMode.h"
#include <gtest/gtest.h>

TEST(OutputProtectionModeTests, ShouldParseModes)
{
    EXPECT_EQ(parseOutputProtectionMode("legacy"), OutputProtectionMode::LEGACY);
    EXPECT_EQ(parseOutputProtectionMode("notify"), OutputProtectionMode::NOTIFY);
    EXPECT_EQ(parseOutputProtectionMode("error"), OutputProtectionMode::ERROR);
    EXPECT_FALSE(parseOutputProtectionMode("auto").has_value());
    EXPECT_FALSE(parseOutputProtectionMode("bogus").has_value());
}

TEST(OutputProtectionModeTests, ShouldPreferExplicitProperty)
{
    EXPECT_EQ(resolveOutputProtectionMode("notify", "error", kAampPipelineName), OutputProtectionMode::NOTIFY);
    EXPECT_EQ(resolveOutputProtectionMode("error", nullptr, kAampPipelineName), OutputProtectionMode::ERROR);
    EXPECT_EQ(resolveOutputProtectionMode("legacy", nullptr, "netflix"), OutputProtectionMode::LEGACY);
}

TEST(OutputProtectionModeTests, ShouldUseEnvironmentOverrideWhenPropertyIsAuto)
{
    EXPECT_EQ(resolveOutputProtectionMode("auto", "legacy", "netflix"), OutputProtectionMode::LEGACY);
    EXPECT_EQ(resolveOutputProtectionMode("auto", "error", kAampPipelineName), OutputProtectionMode::ERROR);
}

TEST(OutputProtectionModeTests, ShouldIgnoreInvalidEnvironmentOverride)
{
    EXPECT_EQ(resolveOutputProtectionMode("auto", "bogus", "netflix"), OutputProtectionMode::ERROR);
    EXPECT_EQ(resolveOutputProtectionMode("auto", "", kAampPipelineName), OutputProtectionMode::LEGACY);
}

TEST(OutputProtectionModeTests, ShouldUseLegacyForAampPipeline)
{
    EXPECT_EQ(resolveOutputProtectionMode("auto", nullptr, kAampPipelineName), OutputProtectionMode::LEGACY);
}

TEST(OutputProtectionModeTests, ShouldDefaultToErrorForOtherPipelines)
{
    EXPECT_EQ(resolveOutputProtectionMode("auto", nullptr, "netflix-pipeline"), OutputProtectionMode::ERROR);
    EXPECT_EQ(resolveOutputProtectionMode("", nullptr, ""), OutputProtectionMode::ERROR);
}

TEST(OutputProtectionModeTests, ShouldConvertModeToString)
{
    EXPECT_STREQ(toString(OutputProtectionMode::LEGACY), "legacy");
    EXPECT_STREQ(toString(OutputProtectionMode::NOTIFY), "notify");
    EXPECT_STREQ(toString(OutputProtectionMode::ERROR), "error");
    EXPECT_STREQ(toString(static_cast<OutputProtectionMode>(-1)), "legacy");
}
