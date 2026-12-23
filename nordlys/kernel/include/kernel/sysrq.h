#pragma once

namespace sysrq {
// Runs one magic-SysRq command (see kernel/core/sysrq.cpp).
void handle(char c);
}  // namespace sysrq
