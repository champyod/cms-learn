#include <initializer_list>

namespace {

auto make_test_config() -> cms::auth::AuthServiceConfig {
  cms::auth::AuthFlowConfig flow;
  flow.webauthn_origin = "https://learn.example.edu";
  flow.webauthn_rp_id = "learn.example.edu";
  flow.webauthn_require_uv = true;
  flow.assertion_issuer = "cms-auth";
  flow.oauth_audience = "cms-api";
  flow.signing_kid = "cms-auth-test";
  flow.default_learner_caps = {"content:read"};
  flow.oidc_providers = {make_provider("https://learn.example.edu")};
  cms::rpc::RuntimeConfig runtime;
  cms::auth::SessionConfig session;
  cms::crypto::EnvelopeSealer sealer = build_sealer();
  return cms::auth::AuthServiceConfig{std::move(runtime),
                                      std::move(flow),
                                      session,
                                      std::move(sealer),
                                      4,
                                      {"cms-gateway", "cms-control", "cms-generator",
                                       "cms-submission", "cms-classroom", "cms-bank"}};
}

auto test_pool(std::string_view dsn) -> std::shared_ptr<cms::db::PgPool> {
  cms::db::PoolConfig config;
  config.dsn = std::string(dsn);
  config.min_connections = 1;
  config.max_connections = 4;
  config.acquire_timeout_ms = 5000;
  config.statement_timeout_ms = 5000;
  config.application_name = "cms_auth_service_test";
  auto pool = cms::db::PgPool::create(config);
  if (!pool) {
    std::cerr << "pool error: " << pool.error().message << '\n';
    return nullptr;
  }
  return *pool;
}

auto insert_principal(cms::db::PgPool& pool, std::string_view email, std::string_view password)
    -> std::string {
  auto id = cms::auth::generate_uuid_v7();
  auto hash = cms::auth::hash_password(password);
  if (!id || !hash) {
    return {};
  }
  auto conn = pool.acquire();
  if (!conn) {
    return {};
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx) {
    return {};
  }
  const std::string sql =
      "INSERT INTO principals (id, kind, email, display_name, status, password_hash,"
      " capabilities) VALUES ($1::uuid, 'learner', $2, 'Test Learner', 'active', $3,"
      " ARRAY['content:read','submission:read']::text[])";
  const std::array<cms::db::PgParam, 3> params{cms::db::PgParam::text(*id),
                                               cms::db::PgParam::text(email),
                                               cms::db::PgParam::text(*hash)};
  auto res = tx->exec_params(sql, params);
  if (!res || !tx->commit()) {
    return {};
  }
  return *id;
}

auto insert_principal_kind(cms::db::PgPool& pool, std::string_view email, std::string_view password,
                           std::string_view kind, std::string_view display_name,
                           std::span<const std::string> caps) -> std::string {
  auto id = cms::auth::generate_uuid_v7();
  auto hash = cms::auth::hash_password(password);
  if (!id || !hash) {
    return {};
  }
  auto conn = pool.acquire();
  if (!conn) {
    return {};
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx) {
    return {};
  }
  std::string cap_array = "{";
  for (std::size_t i = 0; i < caps.size(); ++i) {
    if (i > 0) {
      cap_array.push_back(',');
    }
    cap_array.push_back('"');
    cap_array.append(caps[i]);
    cap_array.push_back('"');
  }
  cap_array.push_back('}');
  const std::string sql =
      "INSERT INTO principals (id, kind, email, display_name, status, password_hash,"
      " capabilities) VALUES ($1::uuid, $2, $3, $4, 'active', $5, $6::text[])";
  const std::array<cms::db::PgParam, 6> params{
      cms::db::PgParam::text(*id),      cms::db::PgParam::text(kind),
      cms::db::PgParam::text(email),    cms::db::PgParam::text(display_name),
      cms::db::PgParam::text(*hash),    cms::db::PgParam::text(cap_array)};
  auto res = tx->exec_params(sql, params);
  if (!res || !tx->commit()) {
    return {};
  }
  return *id;
}

void test_live_login_and_passkey(cms::db::PgPool& pool, cms::auth::AuthServiceConfig& config,
                                 const std::string& principal_id, const std::string& email) {
  // Burns one challenge in its own short committed transaction, as the gRPC handlers do.
  auto burn_challenge = [&pool](std::string_view challenge_id, cms::auth::ChallengeKind kind)
      -> cms::auth::ChallengeRecord {
    auto burn_conn = pool.acquire();
    assert(burn_conn.has_value());
    auto burn_tx = cms::db::PgTransaction::begin(*burn_conn);
    assert(burn_tx.has_value());
    auto record = cms::auth::consume_challenge(*burn_tx, challenge_id, kind);
    assert(record.has_value());
    assert(burn_tx->commit().has_value());
    return *record;
  };
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto resolved = cms::auth::resolve_principal(*tx, principal_id);
    expect(resolved.has_value() && resolved->email == email && resolved->status == "active" &&
               resolved->capabilities.has(cms::authz::Capability::content_read),
           "resolve_principal returns profile and capabilities");
    auto login = cms::auth::password_login(*tx, email, "correct-horse-battery", "TestUA/1.0",
                                           "192.0.2.20", config.session);
    expect(login.has_value() && !login->requires_totp &&
               !login->session.opaque_session_token.empty(),
           "password_login issues browser session");
    if (login) {
      const auto verify = cms::auth::verify_session(
          *tx, login->session.opaque_session_token,
          cms::auth::CsrfCheckInput{true, "same-origin", "", "https://learn.example.edu",
                                    login->session.csrf_token, {}},
          config.session);
      expect(verify.has_value() && verify->valid,
             "verify_session accepts issued session + CSRF");
    }
    expect(!cms::auth::password_login(*tx, email, "wrong-password-123", "UA", "192.0.2.20",
                                      config.session)
                .has_value(),
           "password_login rejects wrong password");
    assert(tx->commit().has_value());
  }
  auto secret = cms::auth::generate_totp_secret();
  assert(secret.has_value());
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto enrolled = cms::auth::enroll_totp_factor(*tx, config.sealer, principal_id, *secret, 1);
    expect(enrolled.has_value(), "TOTP factor enrolled");
    auto now = cms::auth::db_now_epoch(*tx);
    assert(now.has_value());
    auto code = cms::auth::compute_totp_code(*secret, *now);
    assert(code.has_value());
    auto confirmed =
        cms::auth::confirm_totp_enrollment(*tx, config.sealer, principal_id, *code, *now);
    expect(confirmed.has_value(), "TOTP factor enrolled and confirmed");
    assert(tx->commit().has_value());
  }
  {
    std::string challenge_id;
    {
      auto conn = pool.acquire();
      assert(conn.has_value());
      auto tx = cms::db::PgTransaction::begin(*conn);
      assert(tx.has_value());
      auto totp_login = cms::auth::password_login(*tx, email, "correct-horse-battery", "UA",
                                                  "192.0.2.21", config.session);
      expect(totp_login.has_value() && totp_login->requires_totp &&
                 !totp_login->challenge_id.empty(),
             "password_login returns TOTP challenge when factor enabled");
      assert(totp_login.has_value());
      challenge_id = totp_login->challenge_id;
      assert(tx->commit().has_value());
    }
    auto totp_record = burn_challenge(challenge_id, cms::auth::ChallengeKind::totp_login);
    {
      auto conn = pool.acquire();
      assert(conn.has_value());
      auto tx = cms::db::PgTransaction::begin(*conn);
      assert(tx.has_value());
      auto fresh_now = cms::auth::db_now_epoch(*tx);
      assert(fresh_now.has_value());
      auto fresh_code = cms::auth::compute_totp_code(*secret, *fresh_now);
      assert(fresh_code.has_value());
      cms::auth::TotpReplayGuard guard;
      auto totp_session = cms::auth::verify_totp_login(
          *tx, config.sealer, totp_record, *fresh_code, false, &guard, "UA", std::nullopt,
          config.session);
      if (!totp_session) {
        std::cerr << "verify_totp_login error: " << totp_session.error().message << '\n';
      }
      expect(totp_session.has_value() && !totp_session->opaque_session_token.empty(),
             "verify_totp_login issues session on valid TOTP");
      assert(totp_session.has_value());
      assert(tx->commit().has_value());
    }
    {
      auto conn = pool.acquire();
      assert(conn.has_value());
      auto tx = cms::db::PgTransaction::begin(*conn);
      assert(tx.has_value());
      auto replay = cms::auth::consume_challenge(*tx, challenge_id,
                                                 cms::auth::ChallengeKind::totp_login);
      expect(!replay.has_value(), "TOTP challenge is single-use");
      assert(tx->rollback().has_value());
    }
  }
  auto recovery = cms::auth::generate_recovery_codes(2);
  assert(recovery.has_value());
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto stored_codes = cms::auth::store_recovery_codes(*tx, principal_id, *recovery);
    if (!stored_codes) {
      std::cerr << "store_recovery_codes error: " << stored_codes.error().message << '\n';
    }
    expect(stored_codes.has_value(), "recovery codes stored");
    assert(tx->commit().has_value());
  }
  {
    std::string rec_challenge;
    {
      auto conn = pool.acquire();
      assert(conn.has_value());
      auto tx = cms::db::PgTransaction::begin(*conn);
      assert(tx.has_value());
      auto rec_login = cms::auth::password_login(*tx, email, "correct-horse-battery", "UA",
                                                 "192.0.2.22", config.session);
      assert(rec_login.has_value() && rec_login->requires_totp);
      rec_challenge = rec_login->challenge_id;
      assert(tx->commit().has_value());
    }
    auto rec_record = burn_challenge(rec_challenge, cms::auth::ChallengeKind::totp_login);
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    cms::auth::TotpReplayGuard guard;
    auto rec_session = cms::auth::verify_totp_login(
        *tx, config.sealer, rec_record, (*recovery)[0], true, &guard, "UA", std::nullopt,
        config.session);
    expect(rec_session.has_value(), "verify_totp_login accepts single-use recovery code");
    assert(tx->commit().has_value());
  }
  auto passkey_key = cms::crypto::Ed25519Keypair::generate();
  assert(passkey_key.has_value());
  auto cose = cms::auth::encode_cose_ed25519_public_key(passkey_key->public_key());
  assert(cose.has_value());
  const std::vector<std::uint8_t> cred_id{1, 3, 5, 7, 9, 11, 13, 15};
  const std::string origin = config.flow.webauthn_origin;
  const std::string rp_id = config.flow.webauthn_rp_id;
  std::string reg_challenge;
  std::string reg_challenge_b64;
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto reg = cms::auth::begin_passkey_registration(*tx, principal_id, config.flow);
    expect(reg.has_value() && !reg->challenge_id.empty(), "begin_passkey_registration starts");
    assert(reg.has_value());
    auto options = cms::auth::parse_json(reg->public_key_options_json);
    assert(options.has_value());
    auto challenge_b64 = options->string_at("challenge");
    assert(challenge_b64.has_value());
    reg_challenge = reg->challenge_id;
    reg_challenge_b64 = *challenge_b64;
    assert(tx->commit().has_value());
  }
  auto reg_record = burn_challenge(reg_challenge, cms::auth::ChallengeKind::passkey_register);
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    const auto auth_data = make_registration_auth_data(rp_id, cred_id, *cose);
    const auto att_obj = make_attestation_object(auth_data);
    const std::string client_data = "{\"type\":\"webauthn.create\",\"challenge\":\"" +
                                    reg_challenge_b64 + "\",\"origin\":\"" + origin + "\"}";
    const std::string att_json = "{\"id\":\"" + cms::auth::encode_b64url(cred_id) +
                                 "\",\"response\":{\"clientDataJSON\":\"" +
                                 cms::auth::encode_b64url(std::span<const std::uint8_t>(
                                     reinterpret_cast<const std::uint8_t*>(client_data.data()),
                                     client_data.size())) +
                                 "\",\"attestationObject\":\"" +
                                 cms::auth::encode_b64url(att_obj) + "\"}}";
    auto stored = cms::auth::finish_passkey_registration(*tx, principal_id, reg_record, att_json,
                                                         "Laptop", config.flow);
    expect(stored.has_value() && !stored->empty(), "finish_passkey_registration stores credential");
    assert(tx->commit().has_value());
  }
  std::string assert_challenge;
  std::string assert_challenge_b64;
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto start = cms::auth::begin_passkey_assertion(*tx, email, config.flow);
    expect(start.has_value(), "begin_passkey_assertion starts");
    assert(start.has_value());
    auto assert_options = cms::auth::parse_json(start->public_key_options_json);
    assert(assert_options.has_value());
    auto c = assert_options->string_at("challenge");
    assert(c.has_value());
    assert_challenge = start->challenge_id;
    assert_challenge_b64 = *c;
    assert(tx->commit().has_value());
  }
  auto assert_record = burn_challenge(assert_challenge,
                                      cms::auth::ChallengeKind::passkey_assertion);
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto assert_auth = make_assertion_auth_data(rp_id, 1);
    const std::string as_client = "{\"type\":\"webauthn.get\",\"challenge\":\"" +
                                  assert_challenge_b64 + "\",\"origin\":\"" + origin + "\"}";
    const auto cd_hash = sha256_bytes(as_client);
    std::vector<std::uint8_t> signed_data = assert_auth;
    signed_data.insert(signed_data.end(), cd_hash.begin(), cd_hash.end());
    std::array<std::uint8_t, crypto_sign_ed25519_BYTES> sig{};
    crypto_sign_ed25519_detached(sig.data(), nullptr, signed_data.data(), signed_data.size(),
                                 passkey_key->secret_key().data());
    const std::string as_json = "{\"id\":\"" + cms::auth::encode_b64url(cred_id) +
                                "\",\"response\":{\"clientDataJSON\":\"" +
                                cms::auth::encode_b64url(std::span<const std::uint8_t>(
                                    reinterpret_cast<const std::uint8_t*>(as_client.data()),
                                    as_client.size())) +
                                "\",\"authenticatorData\":\"" +
                                cms::auth::encode_b64url(assert_auth) + "\",\"signature\":\"" +
                                cms::auth::encode_b64url(sig) + "\"}}";
    auto pass_session = cms::auth::finish_passkey_assertion(
        *tx, assert_record, as_json, "UA", "192.0.2.23", config.flow, config.session);
    expect(pass_session.has_value() && !pass_session->opaque_session_token.empty(),
           "finish_passkey_assertion issues session");
    assert(tx->commit().has_value());
  }
}

void test_live_oidc(cms::db::PgPool& pool, cms::auth::AuthServiceConfig& config,
                    std::string_view email_domain) {
  RsaTestKey rsa;
  assert(rsa.generate());
  FakeOidcHttp http;
  http.jwks_body = R"({"keys":[{"kty":"RSA","kid":"k1","alg":"RS256","use":"sig","n":")" +
                   rsa.n_b64 + R"(","e":")" + rsa.e_b64 + R"("}]})";
  std::string state;
  std::string email;
  std::string nonce;
  std::int64_t now_epoch = 0;
  std::optional<cms::auth::OidcStateRecord> phase_a;
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto unique = cms::auth::generate_uuid_v7();
    assert(unique.has_value());
    auto begin = cms::auth::begin_oidc_authorize(*tx, config.flow, "school",
                                                 "https://learn.example.edu/auth/oidc/callback",
                                                 "/tasks", "192.0.2.30");
    expect(begin.has_value() && begin->authorization_url.starts_with("https://idp.school.ac.th/"),
           "begin_oidc_authorize returns redirect URL");
    assert(begin.has_value());
    state = begin->state;
    const auto state_hash = sha256_bytes(state);
    auto nonce_res = tx->exec_params(
        "SELECT nonce FROM oidc_auth_states WHERE state_hash = $1::bytea",
        std::array<cms::db::PgParam, 1>{
            cms::db::PgParam::binary(std::as_bytes(std::span<const std::uint8_t>(state_hash)))});
    assert(nonce_res.has_value() && nonce_res->row_count() == 1);
    nonce = std::string(nonce_res->text(0, 0));
    auto now = cms::auth::db_now_epoch(*tx);
    assert(now.has_value());
    now_epoch = *now;
    email = "oidc-" + *unique + "@" + std::string(email_domain);
    auto consumed = cms::auth::consume_oidc_callback_state(*tx, config.flow, "", state, "", "");
    assert(consumed.has_value());
    phase_a = *consumed;
    assert(tx->commit().has_value());
  }
  const std::string payload = "{\"iss\":\"" + config.flow.oidc_providers[0].issuer +
                              "\",\"aud\":\"" + config.flow.oidc_providers[0].client_id +
                              "\",\"sub\":\"sub-" + email + "\",\"email\":\"" + email +
                              "\",\"email_verified\":true,\"nonce\":\"" + nonce +
                              "\",\"name\":\"OIDC Learner\",\"iat\":" +
                              std::to_string(now_epoch - 10) + ",\"exp\":" +
                              std::to_string(now_epoch + 300) + "}";
  http.token_body = "{\"id_token\":\"" + make_id_token(rsa, payload) + "\"}";
  cms::auth::OidcIdTokenVerifier verifier(&http);
  auto claims = cms::auth::exchange_oidc_callback_token(config.flow, http, verifier, *phase_a,
                                                        "auth-code-1", now_epoch);
  assert(claims.has_value());
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto completed = cms::auth::complete_oidc_callback(*tx, config.flow, state, *phase_a, *claims,
                                                       "OIDC-UA", "192.0.2.30", config.session);
    expect(completed.has_value() && completed->newly_provisioned &&
               !completed->session.opaque_session_token.empty(),
           "split OIDC callback provisions learner and issues session");
    if (completed) {
      auto principal = cms::auth::resolve_principal(*tx, completed->session.session.principal_id);
      expect(principal.has_value() && principal->email == email &&
                 principal->display_name == "OIDC Learner",
             "OIDC provisioned principal resolves with name/email");
    }
    assert(tx->commit().has_value());
  }
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto replay = cms::auth::consume_oidc_callback_state(*tx, config.flow, "", state, "", "");
    expect(!replay.has_value(), "OIDC state is single-use");
    assert(tx->rollback().has_value());
  }
}

void test_live_accounts_and_credentials(cms::db::PgPool& pool,
                                        cms::auth::AuthServiceConfig& config,
                                        const std::string& principal_id, const std::string& email) {
  auto conn = pool.acquire();
  assert(conn.has_value());
  auto tx = cms::db::PgTransaction::begin(*conn);
  assert(tx.has_value());
  cms::auth::AccountQuery query;
  query.page_size = 10;
  query.search = email;
  auto page = cms::auth::list_accounts(*tx, config.flow, query);
  expect(page.has_value() && !page->accounts.empty() &&
             page->accounts[0].email == email && page->accounts[0].role == "learner",
         "list_accounts search returns matching account");
  auto stats = cms::auth::get_account_stats(*tx);
  expect(stats.has_value() && stats->active >= 1 && stats->total >= stats->active,
         "get_account_stats counts active principals");

  auto key = cms::auth::ensure_signing_key(*tx, config.sealer, config.flow.signing_kid);
  if (!key) {
    std::cerr << "ensure_signing_key error: " << key.error().message << '\n';
  }
  expect(key.has_value() && !key->kid.empty(), "ensure_signing_key bootstraps active key");
  assert(key.has_value());
  auto jwks = cms::auth::export_jwks(*tx);
  expect(jwks.has_value() && jwks->jwks_json.find(key->kid) != std::string::npos,
         "export_jwks lists active signing key");

  auto mask_of = [](std::initializer_list<std::string_view> names) {
    cms::authz::CapabilityMask mask;
    for (const auto name : names) {
      auto parsed = cms::authz::parse_capability(name);
      assert(parsed.has_value());
      mask.grant(*parsed);
    }
    return mask;
  };
  auto denied = [](cms::Result<cms::auth::MintedAssertion> res) {
    return !res.has_value() && res.error().code == cms::ErrorCode::permission_denied;
  };
  auto learner_session =
      cms::auth::create_session(*tx, principal_id, "LiveTest/1.0", "192.0.2.11", config.session);
  assert(learner_session.has_value());
  const std::string learner_sid = learner_session->session.session_id;

  auto submission_mint = cms::auth::mint_assertion_for_caller(
      *tx, config.sealer, config.flow, "cms-submission", "bank", "cms-submission",
      cms::authz::ActorKind::service, mask_of({"content:read"}), 300);
  expect(submission_mint.has_value() && submission_mint->kid == key->kid,
         "cms-submission may mint aud=bank service assertion with content:read");
  if (submission_mint) {
    cms::crypto::VerifyAssertionOptions options{"bank", "cms-submission", "cms-auth", 0, 5, 300, ""};
    options.now_epoch_seconds = submission_mint->expires_at_epoch - 60;
    auto verified = cms::crypto::verify_assertion(key->keypair.public_key(),
                                                  submission_mint->paseto_assertion, options);
    expect(verified.has_value() && verified->aud == "bank" &&
               verified->peer_san == "cms-submission" && verified->sub == "cms-submission" &&
               verified->actor_kind == "service",
           "minted assertion verifies with bare aud and raw peer SAN");
  }
  expect(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-submission", "classroom", "cms-submission",
             cms::authz::ActorKind::service, mask_of({"classroom:read"}), 60)
             .has_value(),
         "cms-submission may mint aud=classroom classroom:read");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-submission", "classroom", "cms-submission",
             cms::authz::ActorKind::service, mask_of({"content:write"}), 60)),
         "cms-submission classroom mint rejects capabilities outside its ceiling");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-submission", "submission", "cms-submission",
             cms::authz::ActorKind::service, mask_of({"content:read"}), 60)),
         "cms-submission mint rejects an out-of-table target");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-submission", "bank", "cms-submission",
             cms::authz::ActorKind::admin, mask_of({"content:read"}), 60)),
         "cms-submission mint rejects a non-service actor kind");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-submission", "bank", principal_id,
             cms::authz::ActorKind::service, mask_of({"content:read"}), 60)),
         "service caller mint rejects a foreign subject identity");

  auto classroom_minted = cms::auth::mint_assertion_for_caller(
      *tx, config.sealer, config.flow, "cms-classroom", "submission", "classroom",
      cms::authz::ActorKind::service, mask_of({"submission:read"}), 60);
  expect(classroom_minted.has_value(),
         "cms-classroom may mint aud=submission submission:read");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-classroom", "bank", "classroom",
             cms::authz::ActorKind::service, mask_of({"submission:read"}), 60)),
         "cms-classroom mint rejects aud=bank");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-classroom", "submission", "classroom",
             cms::authz::ActorKind::service, mask_of({"content:read"}), 60)),
         "cms-classroom mint rejects capabilities outside submission:read");
  expect(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-control", "auth", "control",
             cms::authz::ActorKind::service, mask_of({}), 60)
             .has_value(),
         "cms-control may mint empty-cap aud=auth service assertion");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-control", "bank", "control",
             cms::authz::ActorKind::service, mask_of({"content:read"}), 60)),
         "cms-control mint rejects aud=bank");
  expect(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-generator", "bank", "generator",
             cms::authz::ActorKind::service, mask_of({"content:write", "generation:write"}), 60)
             .has_value(),
         "cms-generator may mint aud=bank content caps");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-generator", "submission", "generator",
             cms::authz::ActorKind::service, mask_of({"content:write"}), 60)),
         "cms-generator mint rejects aud=submission");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-judge", "bank", "cms-judge",
             cms::authz::ActorKind::service, mask_of({"content:read"}), 60)),
         "mint_assertion_for_caller rejects a caller outside the allowlist");

  auto gateway_learner = cms::auth::mint_assertion_for_caller(
      *tx, config.sealer, config.flow, "cms-gateway", "bank", principal_id,
      cms::authz::ActorKind::learner, mask_of({"content:read", "submission:read"}), 60,
      learner_sid);
  expect(gateway_learner.has_value(),
         "cms-gateway may mint a learner assertion bounded by the principal's live caps");
  if (gateway_learner) {
    cms::crypto::VerifyAssertionOptions options{"bank", "cms-gateway", "cms-auth", 0, 5, 300, ""};
    options.now_epoch_seconds = gateway_learner->expires_at_epoch - 30;
    auto verified = cms::crypto::verify_assertion(key->keypair.public_key(),
                                                  gateway_learner->paseto_assertion, options);
    expect(verified.has_value() && verified->actor_kind == "learner" &&
               verified->sub == principal_id,
           "gateway learner assertion carries learner actor_kind");
  }
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-gateway", "bank", principal_id,
             cms::authz::ActorKind::learner, mask_of({"user:write"}), 60, learner_sid)),
         "cms-gateway learner mint rejects capabilities beyond the live principal caps");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-gateway", "bank", principal_id,
             cms::authz::ActorKind::admin, mask_of({"content:read"}), 60, learner_sid)),
         "cms-gateway mint rejects an actor kind that does not match the principal");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-gateway", "bank",
             "01950000-0000-7000-8000-0000000000ff", cms::authz::ActorKind::learner,
             mask_of({"content:read"}), 60, learner_sid)),
         "cms-gateway mint rejects an unknown principal subject");
  expect(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-gateway", "auth", "gateway",
             cms::authz::ActorKind::service, mask_of({}), 60)
             .has_value(),
         "cms-gateway may mint its own empty-cap service identity for aud=auth");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-gateway", "auth", "cms-submission",
             cms::authz::ActorKind::service, mask_of({}), 60)),
         "cms-gateway mint rejects a service subject that is not its own identity");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-gateway", "auth", "gateway",
             cms::authz::ActorKind::service, mask_of({"content:read"}), 60)),
         "gateway service identity mint rejects capabilities");
  expect(denied(cms::auth::mint_assertion_for_caller(
             *tx, config.sealer, config.flow, "cms-gateway", "bank", principal_id,
             cms::authz::ActorKind::peer_unix, mask_of({"content:read"}), 60)),
         "gateway mint rejects ActorKind::peer_unix");
  expect(!cms::auth::mint_assertion_for_caller(
              *tx, config.sealer, config.flow, "cms-gateway", "unknown-svc", principal_id,
              cms::authz::ActorKind::learner, mask_of({"content:read"}), 60)
              .has_value(),
         "gateway mint rejects an unknown target service");
  auto ttl_now = cms::auth::db_now_epoch(*tx);
  assert(ttl_now.has_value());
  auto capped = cms::auth::mint_assertion_for_caller(
      *tx, config.sealer, config.flow, "cms-gateway", "bank", principal_id,
      cms::authz::ActorKind::learner, mask_of({"content:read"}), 999, learner_sid);
  expect(capped.has_value() && capped->expires_at_epoch > *ttl_now &&
             capped->expires_at_epoch <= *ttl_now + 300,
         "mint TTL is capped to 300 seconds");
  auto unbound = cms::auth::mint_service_assertion_from_db(
      *tx, config.sealer,
      cms::auth::MintServiceAssertionInput{"cms-gateway", "bank", "cms-auth", principal_id,
                                           cms::authz::ActorKind::learner,
                                           mask_of({"content:read"}), 60, 0});
  expect(!unbound.has_value() && unbound.error().code == cms::ErrorCode::permission_denied,
         "human subject mint without session_id or credential_id is rejected");
  auto direct_denied = cms::auth::mint_service_assertion_from_db(
      *tx, config.sealer,
      cms::auth::MintServiceAssertionInput{"cms-submission", "submission", "cms-auth",
                                           "cms-submission", cms::authz::ActorKind::service,
                                           mask_of({"content:read"}), 60, 0});
  expect(!direct_denied.has_value() &&
             direct_denied.error().code == cms::ErrorCode::permission_denied,
         "direct mint_service_assertion_from_db enforces the caller scope table");
  auto direct_gateway = cms::auth::mint_service_assertion_from_db(
      *tx, config.sealer,
      cms::auth::MintServiceAssertionInput{"cms-gateway", "bank", "cms-auth", "gateway",
                                           cms::authz::ActorKind::service, mask_of({}), 60, 0});
  expect(direct_gateway.has_value(),
         "direct mint_service_assertion_from_db allows an in-table gateway service mint");
  auto generator_bank = cms::auth::mint_service_assertion_from_db(
      *tx, config.sealer,
      cms::auth::MintServiceAssertionInput{"cms-generator", "bank", "cms-auth", "cms-generator",
                                           cms::authz::ActorKind::service,
                                           mask_of({"content:read", "content:write",
                                                    "generation:write"}),
                                           60, 0});
  expect(generator_bank.has_value(),
         "cms-generator may mint content:read, content:write and generation:write to bank");
  auto generator_publish = cms::auth::mint_service_assertion_from_db(
      *tx, config.sealer,
      cms::auth::MintServiceAssertionInput{"cms-generator", "bank", "cms-auth", "cms-generator",
                                           cms::authz::ActorKind::service,
                                           mask_of({"content:publish"}), 60, 0});
  expect(denied(generator_publish),
         "cms-generator cannot mint content:publish to bank after ADR 0086 ceiling trim");

  const std::vector<std::string> pat_scopes{"content:read"};
  auto now = cms::auth::db_now_epoch(*tx);
  assert(now.has_value());
  auto pat = cms::auth::create_pat_for_caller(*tx, principal_id, "test-pat", pat_scopes,
                                              *now + 3600);
  expect(pat.has_value() && pat->plaintext_token.starts_with("cmsl_pat_"),
         "create_pat_for_caller issues PAT");
  if (pat) {
    auto intro = cms::auth::introspect_api_credential(
        *tx, config.sealer, pat->plaintext_token, cms::auth::ApiCredentialKind::unspecified,
        config.flow);
    expect(intro.has_value() && intro->active && intro->principal_id == principal_id &&
               intro->effective_caps.has(cms::authz::Capability::content_read),
           "introspect_api_credential resolves PAT with live caps");
  }

  auto oauth_ready = tx->exec_params(
      "SELECT 1 FROM oauth_clients WHERE id = 'cli-test-client'", {});
  if (oauth_ready.has_value() && oauth_ready->row_count() == 1) {
    const std::string verifier = "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
    auto challenge = cms::auth::compute_pkce_s256_challenge(verifier);
    assert(challenge.has_value());
    auto code = cms::auth::create_authorization_code(
        *tx, "cli-test-client", principal_id, "https://cli.example.edu/callback", *challenge,
        "S256", pat_scopes);
    expect(code.has_value(), "OAuth authorization code created");
    if (code) {
      auto exchanged = cms::auth::exchange_oauth_credential(
          *tx, config.sealer, "authorization_code", "cli-test-client", *code,
          "https://cli.example.edu/callback", verifier, "", config.flow);
      expect(exchanged.has_value() && exchanged->ok && !exchanged->access_token.empty(),
             "exchange_oauth_credential issues EdDSA JWT");
      if (exchanged && exchanged->ok) {
        auto intro = cms::auth::introspect_api_credential(
            *tx, config.sealer, exchanged->access_token,
            cms::auth::ApiCredentialKind::oauth_jwt, config.flow);
        expect(intro.has_value() && intro->active && intro->principal_id == principal_id &&
                   intro->effective_caps.has(cms::authz::Capability::content_read),
               "introspect_api_credential verifies OAuth JWT");
        auto refreshed = cms::auth::exchange_oauth_credential(
            *tx, config.sealer, "refresh_token", "cli-test-client", "", "", "",
            exchanged->refresh_token, config.flow);
        expect(refreshed.has_value() && refreshed->ok && !refreshed->theft_detected,
               "exchange_oauth_credential rotates refresh token");
      }
    }
  }
  assert(tx->commit().has_value());
}

void test_live_bootstrap_restart(cms::db::PgPool& pool, cms::auth::AuthServiceConfig& config) {
  auto suffix = cms::auth::generate_uuid_v7();
  assert(suffix.has_value());
  const std::string kid = "cms-auth-restart-" + *suffix;

  std::string first_public_jwk;
  std::string first_fingerprint;
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto cleared = tx->exec_params(
        "UPDATE signing_keys SET active = false, retired_at = now() WHERE active = true", {});
    expect(cleared.has_value(), "retire active signing keys to simulate a fresh auth database");
    auto bootstrap = cms::auth::ensure_signing_key(*tx, config.sealer, kid);
    expect(bootstrap.has_value() && bootstrap->kid == kid,
           "first bootstrap inserts the configured signing kid");
    if (!bootstrap) {
      return;
    }
    first_public_jwk = bootstrap->public_jwk_json;
    first_fingerprint = cms::auth::encode_b64url(bootstrap->keypair.public_key());
    assert(tx->commit().has_value());
  }
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto restarted = cms::auth::ensure_signing_key(*tx, config.sealer, kid);
    expect(restarted.has_value() && restarted->kid == kid,
           "second bootstrap on the same database succeeds");
    if (restarted) {
      expect(restarted->public_jwk_json == first_public_jwk,
             "second bootstrap keeps the stored public JWK");
      expect(cms::auth::encode_b64url(restarted->keypair.public_key()) == first_fingerprint,
             "second bootstrap keeps the same public key material");
    }
    auto rows = tx->exec_params("SELECT count(*)::text FROM signing_keys WHERE kid = $1",
                                std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(kid)});
    expect(rows.has_value() && rows->row_count() == 1 && rows->text(0, 0) == "1",
           "repeated bootstrap stores exactly one row for the kid");
    assert(tx->commit().has_value());
  }
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto idempotent = cms::auth::create_signing_key_if_absent(*tx, config.sealer, kid, 1);
    expect(idempotent.has_value() && !idempotent->inserted,
           "insert-if-absent on an existing kid reports it as already present");
    auto clash = cms::auth::create_signing_key(*tx, config.sealer, kid, 1);
    expect(!clash.has_value() && clash.error().code == cms::ErrorCode::conflict,
           "same kid with a different generated key fails loudly as a conflict");
    assert(tx->rollback().has_value());
  }
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto rows = tx->exec_params("SELECT count(*)::text FROM signing_keys WHERE kid = $1",
                                std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(kid)});
    expect(rows.has_value() && rows->text(0, 0) == "1",
           "conflicting insert leaves the original row untouched");
    assert(tx->rollback().has_value());
  }
}

void test_live_signing_key_material_mismatch(cms::db::PgPool& pool,
                                             cms::auth::AuthServiceConfig& config) {
  auto suffix = cms::auth::generate_uuid_v7();
  assert(suffix.has_value());
  const std::string kid = "cms-auth-mismatch-" + *suffix;
  auto impostor = cms::crypto::Ed25519Keypair::generate();
  assert(impostor.has_value());
  const std::string impostor_x = cms::auth::encode_b64url(impostor->public_key());

  auto conn = pool.acquire();
  assert(conn.has_value());
  auto tx = cms::db::PgTransaction::begin(*conn);
  assert(tx.has_value());
  auto created = cms::auth::create_signing_key_if_absent(*tx, config.sealer, kid, 1);
  expect(created.has_value() && created->inserted, "bootstrap signs a key before the mismatch check");
  assert(created.has_value());
  auto tampered = tx->exec_params(
      "UPDATE signing_keys SET public_jwk = jsonb_set(public_jwk, '{x}', to_jsonb($2::text))"
      " WHERE kid = $1",
      std::array<cms::db::PgParam, 2>{cms::db::PgParam::text(kid),
                                      cms::db::PgParam::text(impostor_x)});
  expect(tampered.has_value(), "rewrite stored public_jwk to foreign key material");
  auto broken = cms::auth::load_signing_key_by_kid(*tx, config.sealer, kid);
  expect(!broken.has_value(),
         "signing key whose public JWK does not match its sealed private key fails loudly");
  auto broken_bootstrap = cms::auth::ensure_signing_key(*tx, config.sealer, kid);
  expect(!broken_bootstrap.has_value(),
         "bootstrap fails loudly when the active signing key cannot be unsealed");
  auto retry_bootstrap = cms::auth::create_signing_key_if_absent(*tx, config.sealer, kid, 1);
  expect(!retry_bootstrap.has_value(),
         "idempotent bootstrap refuses a same-kid row whose key material does not match");
  assert(tx->rollback().has_value());
}

void test_live_unresolvable_active_kid(cms::db::PgPool& pool,
                                       cms::auth::AuthServiceConfig& config) {
  auto suffix = cms::auth::generate_uuid_v7();
  assert(suffix.has_value());
  const std::string kid = "cms-auth-retired-" + *suffix;
  auto conn = pool.acquire();
  assert(conn.has_value());
  auto tx = cms::db::PgTransaction::begin(*conn);
  assert(tx.has_value());
  auto created = cms::auth::create_signing_key(*tx, config.sealer, kid, 1);
  expect(created.has_value(), "store a signing key that will be retired");
  auto retired = tx->exec_params(
      "UPDATE signing_keys SET active = false, retired_at = now() WHERE active = true", {});
  expect(retired.has_value(), "retire every active signing key");
  auto bootstrap = cms::auth::ensure_signing_key(*tx, config.sealer, kid);
  expect(!bootstrap.has_value(),
         "bootstrap fails loudly when the preferred kid exists only as a retired row");
  assert(tx->rollback().has_value());
}

void test_live_teacher_actor_kind(cms::db::PgPool& pool, cms::auth::AuthServiceConfig& config) {
  auto suffix = cms::auth::generate_uuid_v7();
  assert(suffix.has_value());
  const std::string email = "teacher-" + *suffix + "@school.ac.th";
  const std::vector<std::string> teacher_caps{"content:read", "submission:read", "classroom:read",
                                               "classroom:manage"};
  const std::string teacher_id = insert_principal_kind(
      pool, email, "correct-horse-battery", "service", "Teacher One", teacher_caps);
  expect(!teacher_id.empty(), "insert teacher principal with kind service");
  if (teacher_id.empty()) {
    return;
  }
  auto conn = pool.acquire();
  assert(conn.has_value());
  auto tx = cms::db::PgTransaction::begin(*conn);
  assert(tx.has_value());
  auto resolved = cms::auth::resolve_principal(*tx, teacher_id);
  expect(resolved.has_value() && resolved->kind == cms::authz::ActorKind::teacher,
         "principal kind service resolves to the teacher actor kind");
  auto login = cms::auth::password_login(*tx, email, "correct-horse-battery", "UA",
                                         "192.0.2.70", config.session);
  expect(login.has_value() && !login->requires_totp &&
             login->session.session.actor_kind == cms::authz::ActorKind::teacher,
         "teacher password login issues a session with actor kind teacher");
  assert(login.has_value());
  const std::string teacher_sid = login->session.session.session_id;
  cms::authz::CapabilityMask teacher_mask;
  for (const auto name :
       {"content:read", "submission:read", "classroom:read", "classroom:manage"}) {
    auto cap = cms::authz::parse_capability(name);
    assert(cap.has_value());
    teacher_mask.grant(*cap);
  }
  cms::authz::CapabilityMask partial_mask;
  partial_mask.grant(cms::authz::Capability::classroom_read);
  auto minted = cms::auth::mint_assertion_for_caller(
      *tx, config.sealer, config.flow, "cms-gateway", "classroom", teacher_id,
      cms::authz::ActorKind::teacher, partial_mask, 60, teacher_sid);
  expect(minted.has_value(), "gateway may mint a teacher assertion for a teacher principal");
  if (minted) {
    auto key = cms::auth::load_active_signing_key(*tx, config.sealer);
    assert(key.has_value());
    cms::crypto::VerifyAssertionOptions options{"classroom", "cms-gateway", "cms-auth", 0, 5, 300,
                                                ""};
    options.now_epoch_seconds = minted->expires_at_epoch - 30;
    auto verified = cms::crypto::verify_assertion(key->keypair.public_key(),
                                                  minted->paseto_assertion, options);
    expect(verified.has_value() && verified->actor_kind == "teacher" &&
               verified->sub == teacher_id,
           "teacher assertion claim carries actor_kind teacher");
  }
  cms::authz::CapabilityMask over_mask;
  over_mask.grant(cms::authz::Capability::content_write);
  auto over = cms::auth::mint_assertion_for_caller(
      *tx, config.sealer, config.flow, "cms-gateway", "classroom", teacher_id,
      cms::authz::ActorKind::teacher, over_mask, 60, teacher_sid);
  expect(!over.has_value() && over.error().code == cms::ErrorCode::permission_denied,
         "teacher mint rejects capabilities the principal does not hold");
  auto wrong_kind = cms::auth::mint_assertion_for_caller(
      *tx, config.sealer, config.flow, "cms-gateway", "classroom", teacher_id,
      cms::authz::ActorKind::learner, partial_mask, 60, teacher_sid);
  expect(!wrong_kind.has_value() && wrong_kind.error().code == cms::ErrorCode::permission_denied,
         "mint rejects a learner kind for a teacher principal");
  auto admin_suffix = cms::auth::generate_uuid_v7();
  assert(admin_suffix.has_value());
  const std::string admin_email = "admin-" + *admin_suffix + "@school.ac.th";
  const std::vector<std::string> admin_caps{"user:read", "user:write", "content:read"};
  const std::string admin_id = insert_principal_kind(pool, admin_email, "correct-horse-battery",
                                                    "admin", "Admin One", admin_caps);
  expect(!admin_id.empty(), "insert admin principal for gateway admin mint test");
  cms::authz::CapabilityMask admin_mask;
  admin_mask.grant(cms::authz::Capability::user_read);
  auto admin_session =
      cms::auth::create_session(*tx, admin_id, "LiveTest/1.0", "192.0.2.12", config.session);
  assert(admin_session.has_value());
  const std::string admin_sid = admin_session->session.session_id;
  auto admin_mint = cms::auth::mint_assertion_for_caller(
      *tx, config.sealer, config.flow, "cms-gateway", "bank", admin_id,
      cms::authz::ActorKind::admin, admin_mask, 60, admin_sid);
  expect(admin_mint.has_value(),
         "gateway may mint an admin assertion bounded by the admin principal caps");
  auto admin_over = cms::auth::mint_assertion_for_caller(
      *tx, config.sealer, config.flow, "cms-gateway", "bank", admin_id,
      cms::authz::ActorKind::admin, over_mask, 60, admin_sid);
  expect(!admin_over.has_value() && admin_over.error().code == cms::ErrorCode::permission_denied,
         "gateway admin mint rejects capabilities beyond the admin principal caps");
  auto now = cms::auth::db_now_epoch(*tx);
  assert(now.has_value());
  const std::vector<std::string> pat_scopes{"content:read"};
  auto pat = cms::auth::create_pat_for_caller(*tx, teacher_id, "teacher-pat", pat_scopes,
                                              *now + 3600);
  assert(pat.has_value());
  auto intro = cms::auth::introspect_api_credential(
      *tx, config.sealer, pat->plaintext_token, cms::auth::ApiCredentialKind::unspecified,
      config.flow);
  expect(intro.has_value() && intro->active && intro->actor_kind == cms::authz::ActorKind::teacher,
         "PAT introspection reports teacher actor kind for a teacher principal");
  cms::auth::AccountQuery query;
  query.page_size = 10;
  query.search = email;
  auto page = cms::auth::list_accounts(*tx, config.flow, query);
  expect(page.has_value() && !page->accounts.empty() &&
             page->accounts[0].role == "teacher",
         "list_accounts reports AccountRole teacher for a teacher principal");
  assert(tx->commit().has_value());
}

void test_live_challenge_and_erasure_cleanup(cms::db::PgPool& pool,
                                             cms::auth::AuthServiceConfig& config) {
  auto suffix = cms::auth::generate_uuid_v7();
  assert(suffix.has_value());
  const std::string email = "erase-" + *suffix + "@school.ac.th";
  const std::vector<std::string> caps{"content:read"};
  const std::string principal_id = insert_principal_kind(
      pool, email, "correct-horse-battery", "learner", "Erase Me", caps);
  expect(!principal_id.empty(), "insert principal for erasure cleanup test");
  auto conn = pool.acquire();
  assert(conn.has_value());
  auto tx = cms::db::PgTransaction::begin(*conn);
  assert(tx.has_value());
  auto dropped = tx->exec_params(
      "SELECT count(*)::text FROM information_schema.columns"
      " WHERE table_name = 'auth_challenges' AND column_name IN ('attempts', 'credential_id')",
      {});
  expect(dropped.has_value() && dropped->row_count() == 1 && dropped->text(0, 0) == "0",
         "migration 0003 dropped the dead challenge columns");
  auto challenge = cms::auth::generate_webauthn_challenge();
  assert(challenge.has_value());
  auto challenge_id = cms::auth::create_challenge(*tx, cms::auth::ChallengeKind::totp_login,
                                                  principal_id, *challenge, 300);
  expect(challenge_id.has_value(), "challenge created for erasure cleanup test");
  const cms::auth::CloseAccountInput input{principal_id, principal_id,
                                           cms::authz::ActorKind::admin, "test erasure", "", ""};
  auto closed = cms::auth::close_account(*tx, input);
  expect(closed.has_value(), "close_account succeeds");
  auto left = tx->exec_params(
      "SELECT count(*)::text FROM auth_challenges WHERE principal_id = $1::uuid",
      std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(principal_id)});
  expect(left.has_value() && left->text(0, 0) == "0",
         "close_account deletes auth_challenges by principal_id");

  auto expired_challenge_id = cms::auth::generate_uuid_v7();
  assert(expired_challenge_id.has_value());
  std::array<std::uint8_t, 32> challenge_bytes{};
  auto inserted_challenge = tx->exec_params(
      "INSERT INTO auth_challenges (id, kind, challenge, expires_at, created_at)"
      " VALUES ($1::uuid, 'totp_login', $2::bytea, now() - interval '2 hours',"
      "         now() - interval '3 hours')",
      std::array<cms::db::PgParam, 2>{
          cms::db::PgParam::text(*expired_challenge_id),
          cms::db::PgParam::binary(std::as_bytes(std::span<const std::uint8_t>(challenge_bytes)))});
  expect(inserted_challenge.has_value(), "insert expired challenge row for prune test");
  std::array<std::uint8_t, 32> state_hash{};
  const std::string verifier(43, 'a');
  auto inserted_state = tx->exec_params(
      "INSERT INTO oidc_auth_states (state_hash, provider_id, redirect_uri, nonce, pkce_verifier,"
      " expires_at, created_at) VALUES ($1::bytea, 'school',"
      " 'https://learn.example.edu/auth/oidc/callback', 'n', $2,"
      " now() - interval '2 hours 50 minutes', now() - interval '3 hours')",
      std::array<cms::db::PgParam, 2>{
          cms::db::PgParam::binary(std::as_bytes(std::span<const std::uint8_t>(state_hash))),
          cms::db::PgParam::text(verifier)});
  expect(inserted_state.has_value(), "insert expired OIDC state row for prune test");
  auto pruned = cms::auth::prune_expired_auth_rows(*tx);
  expect(pruned.has_value() && pruned->challenges >= 1 && pruned->oidc_states >= 1,
         "prune_expired_auth_rows removes expired challenge and state rows");
  auto gone_challenge = tx->exec_params(
      "SELECT count(*)::text FROM auth_challenges WHERE id = $1::uuid",
      std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(*expired_challenge_id)});
  expect(gone_challenge.has_value() && gone_challenge->text(0, 0) == "0",
         "expired challenge row was pruned");
  auto gone_state = tx->exec_params(
      "SELECT count(*)::text FROM oidc_auth_states WHERE state_hash = $1::bytea",
      std::array<cms::db::PgParam, 1>{
          cms::db::PgParam::binary(std::as_bytes(std::span<const std::uint8_t>(state_hash)))});
  expect(gone_state.has_value() && gone_state->text(0, 0) == "0", "expired OIDC state was pruned");
  assert(tx->commit().has_value());
  (void)config;
}

void test_live_oidc_two_phase(cms::db::PgPool& pool, cms::auth::AuthServiceConfig& config) {
  RsaTestKey rsa;
  assert(rsa.generate());
  FakeOidcHttp http;
  http.jwks_body = R"({"keys":[{"kty":"RSA","kid":"k1","alg":"RS256","use":"sig","n":")" +
                   rsa.n_b64 + R"(","e":")" + rsa.e_b64 + R"("}]})";
  std::string state;
  std::string email;
  cms::auth::OidcStateRecord phase_a;
  bool have_phase_a = false;
  std::int64_t now_epoch = 0;
  {
    auto conn = pool.acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto begin = cms::auth::begin_oidc_authorize(*tx, config.flow, "school",
                                                 "https://learn.example.edu/auth/oidc/callback",
                                                 "/tasks", "192.0.2.60");
    expect(begin.has_value(), "begin OIDC authorize for two-phase callback");
    assert(begin.has_value());
    state = begin->state;
    const auto state_hash = sha256_bytes(state);
    auto nonce_res = tx->exec_params(
        "SELECT nonce FROM oidc_auth_states WHERE state_hash = $1::bytea",
        std::array<cms::db::PgParam, 1>{
            cms::db::PgParam::binary(std::as_bytes(std::span<const std::uint8_t>(state_hash)))});
    assert(nonce_res.has_value() && nonce_res->row_count() == 1);
    const std::string nonce(nonce_res->text(0, 0));
    auto now = cms::auth::db_now_epoch(*tx);
    assert(now.has_value());
    now_epoch = *now;
    auto suffix = cms::auth::generate_uuid_v7();
    assert(suffix.has_value());
    email = "oidc2-" + *suffix + "@school.ac.th";
    const std::string payload = "{\"iss\":\"https://idp.school.ac.th\",\"aud\":\"cms-web\","
                                "\"sub\":\"sub2-" + *suffix + "\",\"email\":\"" + email +
                                "\",\"email_verified\":true,\"nonce\":\"" + nonce +
                                "\",\"name\":\"OIDC Two\",\"iat\":" + std::to_string(now_epoch - 10) +
                                ",\"exp\":" + std::to_string(now_epoch + 300) + "}";
    http.token_body = "{\"id_token\":\"" + make_id_token(rsa, payload) + "\"}";
    auto consumed = cms::auth::consume_oidc_callback_state(*tx, config.flow, "", state, "", "");
    expect(consumed.has_value() && consumed->provider_id == "school",
           "two-phase callback phase 1 consumes state in its own transaction");
    assert(consumed.has_value());
    phase_a = *consumed;
    have_phase_a = true;
    assert(tx->commit().has_value());
  }
  cms::auth::OidcIdTokenVerifier verifier(&http);
  assert(have_phase_a);
  auto claims = cms::auth::exchange_oidc_callback_token(config.flow, http, verifier, phase_a,
                                                        "auth-code-two-phase", now_epoch);
  expect(claims.has_value() && claims->email == email,
         "two-phase callback phase 2 exchanges code and verifies ID token without a transaction");
  assert(claims.has_value());
  {
    auto conn2 = pool.acquire();
    assert(conn2.has_value());
    auto tx2 = cms::db::PgTransaction::begin(*conn2);
    assert(tx2.has_value());
    auto done = cms::auth::complete_oidc_callback(*tx2, config.flow, state, phase_a, *claims,
                                                  "OIDC-UA", "192.0.2.60", config.session);
    expect(done.has_value() && done->newly_provisioned &&
               !done->session.opaque_session_token.empty(),
           "two-phase callback phase 3 links identity and issues session");
    assert(tx2->commit().has_value());
  }
  {
    auto conn3 = pool.acquire();
    assert(conn3.has_value());
    auto tx3 = cms::db::PgTransaction::begin(*conn3);
    assert(tx3.has_value());
    auto again = cms::auth::consume_oidc_callback_state(*tx3, config.flow, "", state, "", "");
    expect(!again.has_value(), "consumed two-phase callback state stays single-use");
    assert(tx3->rollback().has_value());
  }
  std::string state2;
  cms::auth::OidcStateRecord phase2;
  {
    auto conn4 = pool.acquire();
    assert(conn4.has_value());
    auto tx4 = cms::db::PgTransaction::begin(*conn4);
    assert(tx4.has_value());
    auto begin2 = cms::auth::begin_oidc_authorize(*tx4, config.flow, "school",
                                                  "https://learn.example.edu/auth/oidc/callback",
                                                  "/tasks", "192.0.2.61");
    assert(begin2.has_value());
    state2 = begin2->state;
    auto consumed2 = cms::auth::consume_oidc_callback_state(*tx4, config.flow, "", state2, "", "");
    assert(consumed2.has_value());
    phase2 = *consumed2;
    assert(tx4->commit().has_value());
  }
  auto failed = cms::auth::exchange_oidc_callback_token(config.flow, http, verifier, phase2, "",
                                                        now_epoch);
  expect(!failed.has_value(), "exchange with an empty code fails");
  {
    auto conn5 = pool.acquire();
    assert(conn5.has_value());
    auto tx5 = cms::db::PgTransaction::begin(*conn5);
    assert(tx5.has_value());
    auto reused = cms::auth::consume_oidc_callback_state(*tx5, config.flow, "", state2, "", "");
    expect(!reused.has_value(), "failed two-phase exchange leaves the state consumed");
    assert(tx5->rollback().has_value());
  }
}
}  // namespace

class AuthFakePublisher final : public cms::bus::BusPublisher {
 public:
  bool succeed{true};
  int calls{0};
  std::string last_subject;
  std::vector<std::pair<std::string, std::string>> last_headers;
  std::vector<std::uint8_t> last_payload;

  auto publish(std::string_view subject,
               std::span<const std::pair<std::string, std::string>> headers,
               std::span<const std::uint8_t> payload) -> cms::Result<void> override {
    ++calls;
    last_subject = std::string{subject};
    last_headers.assign(headers.begin(), headers.end());
    last_payload.assign(payload.begin(), payload.end());
    if (!succeed) {
      return std::unexpected(
          cms::Error::make(cms::ErrorCode::unavailable, "simulated PubAck failure"));
    }
    return {};
  }
};

void test_live_outbox_relay(cms::db::PgPool& pool) {
  AuthFakePublisher publisher;
  auto adapter = cms::auth::make_outbox_store_adapter(
      std::shared_ptr<cms::db::PgPool>{&pool, [](cms::db::PgPool*) {}},
      cms::auth::AUTH_OUTBOX_STREAM);
  cms::bus::OutboxRelay relay{publisher, cms::bus::RelayPolicy{}};
  cms::db::OutboxRecord event;
  event.aggregate_type = "principal";
  event.aggregate_id = "auth-outbox-relay-test";
  event.subject = "cms.domain.auth.account_closed";
  event.payload_proto_type = "cms.v1.AccountClosedEvent";
  event.payload_bytes = {std::byte{9}, std::byte{8}};
  event.request_id = "req-auth-outbox";
  event.traceparent = "00-11111111111111111111111111111111-2222222222222222-01";
  std::string event_id;
  {
    auto conn = pool.acquire();
    if (conn.has_value()) {
      auto tx = cms::db::PgTransaction::begin(*conn);
      if (tx.has_value()) {
        auto enqueued = cms::db::OutboxStore::enqueue(*tx, event);
        if (enqueued.has_value()) {
          event_id = *enqueued;
        }
        expect(tx->commit().has_value(), "auth outbox relay row committed");
      }
    }
  }
  expect(!event_id.empty(), "auth outbox relay event enqueued");
  if (event_id.empty()) {
    return;
  }
  auto report = relay.relay_batch(adapter, 10);
  expect(report.has_value() && report->claimed >= 1 && report->published >= 1 &&
             publisher.last_subject == "cms.domain.auth.account_closed" &&
             publisher.last_payload == std::vector<std::uint8_t>({9, 8}),
         "auth outbox relay publishes account_closed and marks published after PubAck");
  bool has_msg_id = false;
  for (const auto& [name, value] : publisher.last_headers) {
    if (name == "Nats-Msg-Id" && value == event_id) {
      has_msg_id = true;
    }
  }
  expect(has_msg_id, "auth outbox relay stamps Nats-Msg-Id from row id");
  auto conn = pool.acquire();
  if (conn.has_value()) {
    const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(event_id)};
    auto row = conn->exec_params(
        "SELECT (published_at IS NOT NULL)::text, attempts::text, subject"
        " FROM outbox_events WHERE id = $1::uuid",
        params);
    expect(row.has_value() && row->row_count() == 1 &&
               (row->text(0, 0) == "t" || row->text(0, 0) == "true"),
           "auth outbox row published_at set after PubAck");
  }
}

void run_grpc_tests(const std::shared_ptr<cms::db::PgPool>& pool,
                    cms::auth::AuthServiceConfig& config, const std::string& principal_id,
                    const std::string& email);

void run_live_db_tests(std::string_view dsn) {
  auto pool = test_pool(dsn);
  if (!pool) {
    expect(false, "connect to live cms_auth PG pool");
    return;
  }
  auto config = make_test_config();
  auto suffix = cms::auth::generate_uuid_v7();
  assert(suffix.has_value());
  const std::string email = "svc-" + *suffix + "@school.ac.th";
  const std::string principal_id = insert_principal(*pool, email, "correct-horse-battery");
  expect(!principal_id.empty(), "insert test principal");
  if (principal_id.empty()) {
    return;
  }
  test_live_login_and_passkey(*pool, config, principal_id, email);
  test_live_oidc(*pool, config, "school.ac.th");
  test_live_accounts_and_credentials(*pool, config, principal_id, email);
  test_live_bootstrap_restart(*pool, config);
  test_live_signing_key_material_mismatch(*pool, config);
  test_live_unresolvable_active_kid(*pool, config);
  test_live_teacher_actor_kind(*pool, config);
  test_live_challenge_and_erasure_cleanup(*pool, config);
  test_live_oidc_two_phase(*pool, config);
  test_live_outbox_relay(*pool);
  run_grpc_tests(pool, config, principal_id, email);
}
