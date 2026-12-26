#include "hfc/fine_history.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace hfc {

void FineHistory::add(const std::vector<float>& db, const std::vector<float>& floorDb, double lowHz, double binHz, double utc) {
  if (db.empty() || floorDb.size() != db.size() || !(binHz > 0)) return;
  std::lock_guard<std::mutex> l(mu_);
  if (bins_ != db.size() || lowHz != lowHz_ || binHz != binHz_) {
    rows_.clear();
    bins_ = db.size();
    lowHz_ = lowHz, binHz_ = binHz;
  }
  Row r;
  r.utc = utc;
  r.v.resize(bins_);
  for (std::size_t i = 0; i < bins_; ++i) r.v[i] = static_cast<uint8_t>(std::clamp(40.5f + 4.0f * (db[i] - floorDb[i]), 0.0f, 255.0f));
  const std::size_t most = std::max<std::size_t>(2, maxBytes_ / r.v.size());
  rows_.push_back(std::move(r));
  while (rows_.size() > most || (rows_.size() > 1 && rows_.front().utc < utc - seconds_)) rows_.pop_front();
}

std::string FineHistory::rows(double loHz, double hiHz, double sinceUtc) const {
  std::lock_guard<std::mutex> l(mu_);
  std::size_t from = 0, n = 0;
  if (!rows_.empty() && hiHz > loHz) {
    const double bins = static_cast<double>(bins_);
    const double a = std::clamp(std::floor((loHz - lowHz_) / binHz_ + 0.5), 0.0, bins), b = std::clamp(std::ceil((hiHz - lowHz_) / binHz_ + 0.5), 0.0, bins);
    from = static_cast<std::size_t>(a);
    n = std::min<std::size_t>(4096, static_cast<std::size_t>(std::max(0.0, b - a)));
  }
  std::size_t first = rows_.size();
  while (first > 0 && rows_[first - 1].utc > sinceUtc + 1e-6) --first;
  const std::size_t count = n ? std::min<std::size_t>(65535, rows_.size() - first) : 0;
  std::string out("ZM01");
  auto put16 = [&](std::size_t v) { out += static_cast<char>(v & 0xFF), out += static_cast<char>(v >> 8 & 0xFF); };
  auto putDouble = [&](double v) {
    uint64_t bits;
    std::memcpy(&bits, &v, 8);
    for (int i = 0; i < 8; ++i) out += static_cast<char>(bits >> (8 * i) & 0xFF);
  };
  out.reserve(24 + count * (8 + n));
  put16(n);
  put16(count);
  putDouble(lowHz_ + (static_cast<double>(from) - 0.5) * binHz_);
  putDouble(binHz_);
  for (std::size_t i = rows_.size() - count; i < rows_.size() && n; ++i) {
    putDouble(rows_[i].utc);
    out.append(reinterpret_cast<const char*>(rows_[i].v.data()) + from, n);
  }
  return out;
}

}  // namespace hfc
