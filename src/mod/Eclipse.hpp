#pragma once

namespace mcmod {

/// Add a "Macro Circles" tab to Eclipse's menu when Eclipse is installed (optional dependency).
void setupEclipse();

/// Eclipse's bot is recording or playing back (it would press during a measurement).
bool eclipseBotBusy();

} // namespace mcmod
