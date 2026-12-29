// Can Lean explain the same reads as the search in history.hpp?
// Record the calls as the search sees them. A candidate names each
// call by its invocation position in this one register's event stream.
#include <algorithm>
#include <cassert>
#include <iostream>
#include <sstream>

#include "history.hpp"

namespace quorumkit::abd::test {
namespace {

std::string Bytes(const std::string& value) {
  if (value.empty()) {
    return "-";
  }

  std::ostringstream encoded;
  for (unsigned char byte : value) {
    if (encoded.tellp() != 0) {
      encoded << ',';
    }
    encoded << static_cast<unsigned>(byte);
  }

  return encoded.str();
}

struct Call {
  Request request;
  uint64_t start;
  std::optional<std::string> input;
  uint64_t end = 0;
  std::optional<std::string> answer = std::nullopt;
  bool refused = false;
};

class Tape {
 public:
  void Write(Request request, const std::string& value) {
    history_.BeginWrite(request, value);
    calls_.push_back({request, ++tick_, value});
  }

  void Read(Request request) {
    history_.BeginRead(request);
    calls_.push_back({request, ++tick_, std::nullopt});
  }

  void Answer(Request request, const std::string& value) {
    history_.Read(request, value);
    auto& call = Find(request);
    call.end = ++tick_;
    call.answer = value;
  }

  void Saved(Request request) {
    history_.Written(request);
    Find(request).end = ++tick_;
  }

  void Refuse(Request request) {
    // This test refused the call before any store could see it.
    history_.Reject(request);
    auto& call = Find(request);
    call.end = ++tick_;
    call.refused = true;
  }

  void Lost(Request request) {
    history_.LoseReply(request);
    ++tick_;
  }

  void Candidate() {
    const auto witness = std::get<Witness>(history_.Check());
    Emit(tick_, witness.order, "pass");
  }

  uint64_t ConflictEnd() const { return std::get<Conflict>(history_.Check()).through; }

  void Emit(uint64_t through, const std::vector<Request>& order, const std::string& expected) {
    std::cout << "register1|" << through << '|' << Bytes(initial_);

    for (const auto& call : calls_) {
      if (call.start > through || (call.refused && call.end <= through)) {
        continue;
      }

      const bool done = call.end != 0 && call.end <= through;
      std::cout << '|' << call.request.client << ' ' << call.start << ' ';
      if (call.input) {
        std::cout << "write " << Bytes(*call.input);
      } else {
        std::cout << "read";
      }

      if (done) {
        std::cout << ' ' << call.end;
        if (call.answer) {
          std::cout << ' ' << Bytes(*call.answer);
        }
      } else {
        std::cout << " pending";
      }
    }

    std::cout << "|order";
    for (Request request : order) {
      std::cout << ' ' << Find(request).start;
    }
    std::cout << '|' << expected << '\n';
  }

 private:
  Call& Find(Request request) {
    auto found = std::ranges::find(calls_, request, &Call::request);
    assert(found != calls_.end());
    return *found;
  }

  std::string initial_ = "Gale";
  History history_{initial_};
  uint64_t tick_ = 0;
  std::vector<Call> calls_;
};

constexpr Request kAlice{0, 1};
constexpr Request kBob{1, 1};
constexpr Request kCarol{2, 1};

void Interrupted() {
  Tape tape;
  tape.Write(kAlice, "Steve");
  tape.Read(kBob);
  tape.Answer(kBob, "Steve");
  tape.Candidate();
  tape.Emit(3, {kBob}, "fail 0");

  tape.Read(kCarol);
  auto early = tape;
  early.Answer(kCarol, "Gale");
  early.Lost(kAlice);
  early.Read({3, 1});

  // Bob returned before Carol started. Try every place for Alice in
  // that order, including leaving her unanswered call out altogether.
  const auto through = early.ConflictEnd();
  assert(through == 5);
  early.Emit(through, {kBob, kCarol}, "fail 0");
  early.Emit(through, {kAlice, kBob, kCarol}, "fail 2");
  early.Emit(through, {kBob, kAlice, kCarol}, "fail 0");
  early.Emit(through, {kBob, kCarol, kAlice}, "fail 0");

  tape.Answer(kCarol, "Steve");
  tape.Lost(kAlice);
  tape.Candidate();
}

void Overlap() {
  Tape tape;
  tape.Write(kAlice, "Steve");
  tape.Write(kBob, "Shirley");
  tape.Saved(kAlice);
  tape.Saved(kBob);
  tape.Read(kCarol);
  tape.Answer(kCarol, "Steve");
  tape.Candidate();
  tape.Emit(6, {kAlice, kBob, kCarol}, "fail 2");

  const std::string name("A\0B", 3);
  tape.Write({0, 2}, name);
  tape.Saved({0, 2});
  tape.Read({1, 2});
  tape.Answer({1, 2}, name);
  tape.Read({2, 2});
  tape.Candidate();
}

void Refused() {
  Tape tape;
  tape.Write(kAlice, "");
  tape.Refuse(kAlice);
  tape.Read(kBob);
  tape.Answer(kBob, "");
  tape.Emit(tape.ConflictEnd(), {kBob}, "fail 0");

  Tape empty;
  empty.Write(kAlice, "");
  empty.Saved(kAlice);
  empty.Read(kBob);
  empty.Answer(kBob, "");
  empty.Candidate();
}

}  // namespace
}  // namespace quorumkit::abd::test

int main() {
  using namespace quorumkit::abd::test;

  Interrupted();
  Overlap();
  Refused();
}
