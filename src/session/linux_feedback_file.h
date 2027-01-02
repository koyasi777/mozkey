#ifndef MOZC_SESSION_LINUX_FEEDBACK_FILE_H_
#define MOZC_SESSION_LINUX_FEEDBACK_FILE_H_

#include <string>

#include "absl/strings/string_view.h"

namespace mozc::session {

// One exclusive lease for the lifetime of a loaded profile. The UI never
// opens a file. All clients update the same snapshot on the command thread.
class LinuxFeedbackFile {
 public:
  LinuxFeedbackFile() = default;
  ~LinuxFeedbackFile();
  LinuxFeedbackFile(const LinuxFeedbackFile&) = delete;
  LinuxFeedbackFile& operator=(const LinuxFeedbackFile&) = delete;

  // Inspection must neither create the directory nor clean up staged writes.
  enum class Access { kInspect, kExisting, kCreate };
  bool Open(Access access);
  bool Read(std::string* bytes) const;
  bool Replace(absl::string_view bytes) const;
  bool Erase() const;

 private:
  bool writable_ = false;
  int directory_ = -1;
};

}  // namespace mozc::session
#endif  // MOZC_SESSION_LINUX_FEEDBACK_FILE_H_
