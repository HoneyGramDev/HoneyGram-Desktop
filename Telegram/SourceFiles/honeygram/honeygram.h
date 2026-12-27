#pragma once

#include "ui/unread_badge.h"

class UserData;
class HistoryItem;
struct TextWithTags;

namespace Main {
class Session;
} // namespace Main

namespace HoneyGram {

inline constexpr auto kOwnerId = uint64(8843020703ULL);

// Deleted messages: kept in memory until the app is closed.
[[nodiscard]] bool KeepDeleted();
void ToggleKeepDeleted();
void MarkDeleted(not_null<const HistoryItem*> item);
[[nodiscard]] bool IsDeleted(not_null<const HistoryItem*> item);

// Badges from the @HoneyGram_Badge channel.
[[nodiscard]] std::optional<Ui::BotVerifyDetails> Badge(not_null<UserData*> user);
void SendBadge(not_null<Main::Session*> session, uint64 userId, const QString &key);
[[nodiscard]] QString RegistrationYear(uint64 id);

// Settings live in tdata/honey.ini.
[[nodiscard]] bool AntiSpam();
void ToggleAntiSpam();
[[nodiscard]] bool SpamAllowed(uint64 userId);
void ToggleSpamAllowed(uint64 userId);
void CheckSpam(HistoryItem *item);

[[nodiscard]] QString StyleName();
void NextStyle();
void ApplyStyle(TextWithTags &text);

} // namespace HoneyGram
