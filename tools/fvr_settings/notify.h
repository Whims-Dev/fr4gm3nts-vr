#pragma once
// Desktop notices for problems the VR panel can't show (see notify.cpp).

namespace notify {

enum class Kind { None = 0, OldQuestApp = 1, NewerQuestApp = 2 };

void Start();
void Update(Kind kind); // what the driver reports now; cheap, call often (any thread)
void Stop();

} // namespace notify
