// Updating pc itself from the git checkout it was built from.
#pragma once

namespace pc {

// Gets new commits, builds, and replaces the installed pc. Returns the exit code.
int update(bool colors);

}  // namespace pc
