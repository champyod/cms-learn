#include <stdexcept>
#include <variant>
#include <vector>

#include <drogon/orm/DbConfig.h>
#include <trantor/net/EventLoop.h>

// The gateway never talks to a database. Drogon's static archive was built with its PostgreSQL ORM,
// and its HTTP core references DbClientManager, so these stubs keep libpq out of the gateway link.
namespace drogon::orm {

class DbClientManager {
 public:
  DbClientManager() = default;
  // NOLINTNEXTLINE(performance-trivially-destructible): out-of-line anchor keeps Drogon's ORM archive member out of the link
  ~DbClientManager();
  void addDbClient(const std::variant<PostgresConfig, MysqlConfig, Sqlite3Config>& config);
  void createDbClients(const std::vector<trantor::EventLoop*>& loops);
  [[nodiscard]] bool areAllDbClientsAvailable() const;
};

DbClientManager::~DbClientManager() = default;

void DbClientManager::addDbClient(
    const std::variant<PostgresConfig, MysqlConfig, Sqlite3Config>& config) {
  static_cast<void>(config);
  throw std::runtime_error("gateway has no database client");
}

void DbClientManager::createDbClients(const std::vector<trantor::EventLoop*>& loops) {
  static_cast<void>(loops);
}

bool DbClientManager::areAllDbClientsAvailable() const { return true; }

}  // namespace drogon::orm
