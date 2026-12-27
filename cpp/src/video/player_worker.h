#pragma once
#include <string>
#include <vector>

// The process that plays or re-exports a recorded MP4. Graphics drivers keep a few hundred
// megabytes once video has been decoded, and only the end of the process gives them back.
namespace jietuba::video {
// args are the UTF-8 arguments after --video-player-worker: "play" and the file, or "export"
// with the task as the first line on stdin. Returns the exit code.
//
// play, on Windows only, takes the commands play, pause, seek (time), range (start, end), rate and
// mute (value), and ends with its input; it reports ready, frame, finished and error.
// export is cancelled by the end of its input; it reports progress, complete, cancelled and error.
int player_main(const std::vector<std::string> &args);
}
