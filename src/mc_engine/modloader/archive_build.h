#pragma once

namespace mc::modloader {

// Prepare the mod archives once per session, unless this is a clean launch.
void BuildModArchives();

namespace archive_build {
void Reset();
void BuildEnabled();
}  // namespace archive_build

}  // namespace mc::modloader
