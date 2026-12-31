#include <iostream>
#include <string>

#include <cms/gateway/fakes.hpp>
#include <cms/gateway/routes.hpp>

int main() {
  cms::gateway::FakeBackend backend;
  backend.sign_in();
  cms::gateway::GatewayConfig config;
  config.public_origin = "https://cms.example.org";
  config.default_locale = "en";
  config.static_root = std::string(CMS_GATEWAY_WEB_ROOT) + "/public";
  cms::gateway::GatewayRouter router(backend.services(), config);
  cms::gateway::Request request = cms::gateway::make_request(
      "GET", "/tasks/two-sum",
      {cms::gateway::Header{"Cookie", "__Host-cms_session=test-session"}});
  cms::gateway::Response response = router.handle(request).sync_wait();
  if (response.status != 200) {
    std::cerr << "solver render failed with status " << response.status << '\n';
    return 1;
  }
  std::cout << response.body;
  return 0;
}
