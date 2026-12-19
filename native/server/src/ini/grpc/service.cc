#include <grpcpp/grpcpp.h>

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "grpc/server/service_factories.hpp"
#include "linuxcnc/v1/ini.grpc.pb.h"
#include "linuxcnc_grpc/linuxcnc/active_ini.hpp"
#include "linuxcnc_grpc/linuxcnc/pocket_offsets.hpp"

namespace linuxcnc::server::detail {
namespace {
class IniServiceImpl final : public linuxcnc::v1::IniService::CallbackService,
                             public ManagedGrpcService {
 public:
  explicit IniServiceImpl(std::shared_ptr<const ActiveIni> ini)
      : ini_(std::move(ini)) {
    try {
      pocket_offsets_ = read_pocket_offsets(*ini_);
    } catch (const std::runtime_error& error) {
      // LinuxCNC does not start with this INI; the snapshot is not reported
      // with pocket offsets that are not known.
      pocket_offsets_error_ = error.what();
    }
  }
  ::grpc::Service* service() noexcept override { return this; }
  void shutdown() override {}
  ::grpc::ServerUnaryReactor* Read(
      ::grpc::CallbackServerContext* context, const google::protobuf::Empty*,
      linuxcnc::v1::IniSnapshot* response) override {
    auto* reactor = context->DefaultReactor();
    if (pocket_offsets_error_) {
      reactor->Finish(::grpc::Status(::grpc::StatusCode::FAILED_PRECONDITION,
                                     *pocket_offsets_error_));
      return reactor;
    }
    for (const auto& entry : ini_->entries()) {
      auto* value = response->add_entries();
      value->set_section(entry.section);
      value->set_key(entry.key);
      value->set_value(entry.value);
    }
    for (const auto& pocket : pocket_offsets_) {
      auto* values = response->add_pocket_offsets()->mutable_values();
      values->Add(pocket.begin(), pocket.end());
    }
    reactor->Finish(::grpc::Status::OK);
    return reactor;
  }

 private:
  const std::shared_ptr<const ActiveIni> ini_;
  std::vector<PocketOffset> pocket_offsets_;
  std::optional<std::string> pocket_offsets_error_;
};
}  // namespace
std::unique_ptr<ManagedGrpcService> make_ini_service(
    std::shared_ptr<const ActiveIni> ini) {
  return std::make_unique<IniServiceImpl>(std::move(ini));
}
}  // namespace linuxcnc::server::detail
