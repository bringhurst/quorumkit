#pragma once

#include <brpc/authenticator.h>

#include <string>
#include <utility>

namespace quorumkit::braft::test {

// A test double for two known identities on loopback. The service still
// has to decide which operations each identity may perform.
class TestAuthenticator final : public brpc::Authenticator {
 public:
  explicit TestAuthenticator(std::string user) : user_(std::move(user)) {}

  int GenerateCredential(std::string* credential) const override {
    *credential = user_;
    return 0;
  }

  int VerifyCredential(const std::string& credential, const butil::EndPoint&,
                       brpc::AuthContext* context) const override {
    if (credential != "first" && credential != "second") {
      return -1;
    }

    context->set_user(credential);
    return 0;
  }

 private:
  std::string user_;
};

}  // namespace quorumkit::braft::test
