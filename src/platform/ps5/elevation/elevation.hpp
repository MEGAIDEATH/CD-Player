/*
 * UHD Player - Cooperative sandbox-escape client.
 *
 * UHD Player ships with no kernel exploit of its own. It unsandboxes itself
 * by asking a jailbreak daemon that is already resident on the console, using
 * the etaHEN jailbreak-on-demand protocol: the app writes its PID to
 * /download0/etahen_jailbreak (inside its own sandbox), the daemon bumps the
 * process credentials and escapes the sandbox, then deletes the request.
 *
 * Any daemon that speaks that protocol works, with no per-app setup:
 *   - the bundled Lapy JB Daemon (daemon/), or
 *   - etaHEN itself.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cstdint>

namespace elevation
{
enum class Capability : std::uint32_t
{
    filesystem = 1,
};

enum class Status : std::uint32_t
{
    ok = 0,              // /data is writable: the sandbox escape is in effect
    invalid_request = 1, // bad capability or PID
    unavailable = 5,     // could not publish the request file
    apply_failed = 7,    // a daemon answered but /data stayed unwritable
    timeout = 11,        // no daemon answered within the deadline
};

// Call once during single-threaded startup. Returns ok only when /data is
// usable afterwards; on anything else the caller falls back to /download0.
[[nodiscard]] Status request(Capability capability) noexcept;

// "existing", "daemon", "timeout" or "none" - for the session log.
[[nodiscard]] const char *path() noexcept;
} // namespace elevation
