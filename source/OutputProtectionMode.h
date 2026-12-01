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

#pragma once

#include <optional>
#include <string>

/**
 * @brief How the sink reports output protection (HDCP) loss to the application.
 *
 * LEGACY: no opt-in to Rialto reporting; protected frames are dropped silently and only
 *         the "HDCPProtectionFailure" application message is posted on recovery.
 * NOTIFY: posts a "rialto-output-protection" element message with state "restricted" on loss
 *         and "restored" on recovery (plus "HDCPProtectionFailure").
 * ERROR:  posts one GST_STREAM_ERROR_DECRYPT error on loss; "restored" message on recovery.
 */
enum class OutputProtectionMode
{
    LEGACY,
    NOTIFY,
    ERROR
};

constexpr const char *kOutputProtectionModeAuto{"auto"};
constexpr const char *kAampPipelineName{"AAMPGstPlayerPipeline"};
constexpr const char *kOutputProtectionModeEnv{"RIALTO_OUTPUT_PROTECTION_MODE"};

inline std::optional<OutputProtectionMode> parseOutputProtectionMode(const std::string &mode)
{
    if (mode == "legacy")
        return OutputProtectionMode::LEGACY;
    if (mode == "notify")
        return OutputProtectionMode::NOTIFY;
    if (mode == "error")
        return OutputProtectionMode::ERROR;
    return std::nullopt;
}

inline const char *toString(OutputProtectionMode mode)
{
    switch (mode)
    {
    case OutputProtectionMode::LEGACY:
        return "legacy";
    case OutputProtectionMode::NOTIFY:
        return "notify";
    case OutputProtectionMode::ERROR:
        return "error";
    }
    return "legacy";
}

/**
 * @brief Resolves the effective mode.
 *
 * Order: explicit property (not "auto") > RIALTO_OUTPUT_PROTECTION_MODE > AAMP pipeline name (legacy,
 * temporary compatibility for AAMP builds that predate the property) > error.
 */
inline OutputProtectionMode resolveOutputProtectionMode(const std::string &property, const char *envValue,
                                                        const std::string &topLevelPipelineName)
{
    if (auto mode = parseOutputProtectionMode(property))
        return *mode;
    if (envValue)
    {
        if (auto mode = parseOutputProtectionMode(envValue))
            return *mode;
    }
    if (topLevelPipelineName == kAampPipelineName)
        return OutputProtectionMode::LEGACY;
    return OutputProtectionMode::ERROR;
}
