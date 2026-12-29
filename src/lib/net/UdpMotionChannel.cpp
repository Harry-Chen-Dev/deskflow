/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "net/UdpMotionChannel.h"

#include <QtEndian>
#include <cstring>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

namespace {
using Channel = UdpMotionChannel;
using Context = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;
constexpr size_t headerSize = 20;
constexpr size_t payloadSize = 5;
constexpr size_t tagSize = 16;
constexpr size_t tagOffset = headerSize + payloadSize;
static_assert(tagOffset + tagSize == Channel::Packet{}.size());

// The sender determines the nonce domain. Sequence zero is used once per
// direction. Retries retransmit the exact cached ciphertext and tag.
std::array<uint8_t, 12> nonce(Channel::Role sender, uint64_t seq)
{
  std::array<uint8_t, 12> iv;
  qToBigEndian<quint32>(sender == Channel::Role::Server ? 1 : 2, iv.data());
  qToBigEndian<quint64>(seq, iv.data() + 4);
  return iv;
}
} // namespace

bool Channel::disabled()
{
  return qEnvironmentVariableIntValue("DESKFLOW_DISABLE_UDP") == 1;
}

Channel::Setup::~Setup()
{
  OPENSSL_cleanse(key.data(), key.size());
}

std::optional<Channel::Setup> Channel::Setup::generate(uint16_t port)
{
  Setup setup;
  setup.port = port;
  if (!port || RAND_bytes(reinterpret_cast<unsigned char *>(&setup.sessionId), sizeof(setup.sessionId)) != 1 ||
      !setup.sessionId || RAND_bytes(setup.key.data(), static_cast<int>(setup.key.size())) != 1) {
    return std::nullopt;
  }
  return setup;
}

std::string Channel::Setup::serialize() const
{
  std::string data(wireSize, '\0');
  qToBigEndian<quint16>(port, data.data());
  qToBigEndian<quint64>(sessionId, data.data() + 2);
  std::memcpy(data.data() + 10, key.data(), key.size());
  return data;
}

std::optional<Channel::Setup> Channel::Setup::deserialize(std::string_view data)
{
  if (data.size() != wireSize) {
    return std::nullopt;
  }
  Setup setup;
  setup.port = qFromBigEndian<quint16>(data.data());
  setup.sessionId = qFromBigEndian<quint64>(data.data() + 2);
  if (!setup.port || !setup.sessionId) {
    return std::nullopt;
  }
  std::memcpy(setup.key.data(), data.data() + 10, setup.key.size());
  return setup;
}

Channel::UdpMotionChannel(Role role, const Setup &setup) : m_role(role), m_setup(setup)
{
  m_handshake = seal({role == Role::Server ? Type::ProbeAck : Type::Probe, 0, 0, 0, 0});
}

std::optional<uint64_t> Channel::sessionId(std::span<const uint8_t> bytes)
{
  if (bytes.size() != Packet{}.size() || bytes[0] != 'D' || bytes[1] != 'U' || bytes[2] != 1) {
    return std::nullopt;
  }
  return qFromBigEndian<quint64>(bytes.data() + 4);
}

std::optional<Channel::Packet> Channel::move(int16_t x, int16_t y, uint8_t flags)
{
  if (m_role != Role::Server || m_txSeq == UINT64_MAX) {
    return std::nullopt;
  }
  return seal({Type::MouseMoveAbs, ++m_txSeq, x, y, flags});
}

std::optional<Channel::Packet> Channel::seal(const Message &message) const
{
  Packet packet{'D', 'U', 1, static_cast<uint8_t>(message.type)};
  auto *data = packet.data();
  qToBigEndian<quint64>(m_setup.sessionId, data + 4);
  qToBigEndian<quint64>(message.seq, data + 12);
  uint8_t plain[payloadSize];
  qToBigEndian<qint16>(message.x, plain);
  qToBigEndian<qint16>(message.y, plain + 2);
  plain[4] = message.flags;

  const auto iv = nonce(m_role, message.seq);
  Context ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
  int written = 0;
  if (!ctx || EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, m_setup.key.data(), iv.data()) != 1 ||
      EVP_EncryptUpdate(ctx.get(), nullptr, &written, data, headerSize) != 1 ||
      EVP_EncryptUpdate(ctx.get(), data + headerSize, &written, plain, payloadSize) != 1 || written != payloadSize ||
      EVP_EncryptFinal_ex(ctx.get(), data + tagOffset, &written) != 1 || written != 0 ||
      EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, tagSize, data + tagOffset) != 1) {
    return std::nullopt;
  }
  return packet;
}

std::optional<Channel::Message> Channel::open(std::span<const uint8_t> bytes)
{
  if (sessionId(bytes) != m_setup.sessionId) {
    return std::nullopt;
  }
  const auto type = static_cast<Type>(bytes[3]);
  const auto seq = qFromBigEndian<quint64>(bytes.data() + 12);
  const auto expected = m_role == Role::Server ? Type::Probe : Type::ProbeAck;
  if (type == Type::MouseMoveAbs && m_role == Role::Client) {
    if (seq <= m_lastRxSeq) {
      ++m_stale;
      return std::nullopt;
    }
  } else if (type != expected || seq != 0) {
    return std::nullopt;
  }

  const auto iv = nonce(m_role == Role::Server ? Role::Client : Role::Server, seq);
  Context ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
  uint8_t plain[payloadSize + EVP_MAX_BLOCK_LENGTH];
  uint8_t tag[tagSize];
  std::memcpy(tag, bytes.data() + tagOffset, tagSize);
  int written = 0;
  if (!ctx || EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, m_setup.key.data(), iv.data()) != 1 ||
      EVP_DecryptUpdate(ctx.get(), nullptr, &written, bytes.data(), headerSize) != 1 ||
      EVP_DecryptUpdate(ctx.get(), plain, &written, bytes.data() + headerSize, payloadSize) != 1 ||
      written != payloadSize || EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, tagSize, tag) != 1 ||
      EVP_DecryptFinal_ex(ctx.get(), plain + payloadSize, &written) != 1 || written != 0) {
    return std::nullopt;
  }

  // An unauthenticated sequence must never advance the replay window.
  if (type == Type::MouseMoveAbs) {
    m_lastRxSeq = seq;
  }
  return Message{type, seq, qFromBigEndian<qint16>(plain), qFromBigEndian<qint16>(plain + 2), plain[4]};
}
