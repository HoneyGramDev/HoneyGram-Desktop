#include "honeygram/honeygram.h"

#include "api/api_common.h"
#include "apiwrap.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "settings.h"
#include "api/api_blocked_peers.h"
#include "data/data_document.h"
#include "data/data_media_types.h"
#include "ui/widgets/fields/input_field.h"

#include <QtCore/QSettings>

#include <QtCore/QFile>

namespace HoneyGram {
namespace {

// Channel records: "hg:add:ID:KEY[:reason]", "hg:del:ID[:KEY]"
// and "hg:icon:KEY" followed by a custom emoji.
constexpr const char *kKeys[] = { "owner", "mod", "support", "verified", "dev" };
constexpr const char *kTitles[] = { "Создатель", "Модератор", "Поддержал Honey", "Проверенный", "Разработчик" };

struct Loading {
	std::map<uint64, std::map<int, QString>> badges;
	std::map<int, uint64> icons;
	base::flat_set<QString> seen;
};

struct State {
	std::map<uint64, Ui::BotVerifyDetails> badges;
	std::vector<uint64> fallback;
	base::flat_set<std::pair<const void*, MsgId>> deleted;
	crl::time loaded = 0;
};

State &Current() {
	static auto state = State();
	return state;
}

int Index(const QString &key) {
	for (auto i = 0; i != int(std::size(kKeys)); ++i) {
		if (key == QString::fromLatin1(kKeys[i])) {
			return i;
		}
	}
	return -1;
}

QString KeepOffPath() {
	return cWorkingDir() + u"tdata/honey_keep_off"_q;
}

std::pair<const void*, MsgId> Key(not_null<const HistoryItem*> item) {
	return { item->history().get(), item->id };
}

void Finish(not_null<Main::Session*> session, const Loading &loading) {
	auto &state = Current();
	auto before = state.badges;
	state.badges.clear();
	for (const auto &[id, own] : loading.badges) {
		if (own.empty()) {
			continue;
		}
		const auto first = own.begin()->first;
		const auto found = loading.icons.find(first);
		const auto icon = (found != loading.icons.end())
			? found->second
			: state.fallback.empty()
			? uint64(0)
			: state.fallback[first % state.fallback.size()];
		auto lines = QStringList();
		for (const auto &[index, reason] : own) {
			auto line = QString::fromUtf8(kTitles[index]);
			if (!reason.isEmpty()) {
				line += u": "_q + reason;
			}
			lines.push_back(line);
		}
		state.badges[id] = Ui::BotVerifyDetails{
			.botId = UserId(0),
			.iconId = DocumentId(icon),
			.description = TextWithEntities{ lines.join(u", "_q) },
		};
	}
	for (const auto &[id, details] : before) {
		if (!state.badges.contains(id)) {
			if (const auto user = session->data().userLoaded(UserId(id))) {
				user->setBotVerifyDetails({});
			}
		}
	}
	for (const auto &[id, details] : state.badges) {
		if (const auto user = session->data().userLoaded(UserId(id))) {
			user->setBotVerifyDetails(details);
		}
	}
}

// Newest posts come first, so the newest record wins.
void Page(
		not_null<Main::Session*> session,
		not_null<PeerData*> channel,
		int offsetId,
		std::shared_ptr<Loading> loading,
		int page) {
	session->api().request(MTPmessages_GetHistory(
		channel->input(),
		MTP_int(offsetId),
		MTP_int(0),
		MTP_int(0),
		MTP_int(100),
		MTP_int(0),
		MTP_int(0),
		MTP_long(0)
	)).done([=](const MTPmessages_Messages &result) {
		auto lastId = 0;
		result.match([](const MTPDmessages_messagesNotModified &) {
		}, [&](const auto &data) {
			for (const auto &message : data.vmessages().v) {
				message.match([&](const MTPDmessage &m) {
					lastId = m.vid().v;
					const auto p = qs(m.vmessage()).trimmed().split(':');
					if (p.size() < 3 || p[0] != u"hg"_q) {
						return;
					}
					if (p[1] == u"icon"_q) {
						const auto index = Index(p[2].section(' ', 0, 0));
						const auto entities = m.ventities();
						if (index < 0 || !entities) {
							return;
						}
						for (const auto &entity : entities->v) {
							entity.match([&](const MTPDmessageEntityCustomEmoji &e) {
								loading->icons.emplace(index, uint64(e.vdocument_id().v));
							}, [](const auto &) {
							});
						}
						return;
					}
					const auto id = p[2].toULongLong();
					const auto key = (p.size() > 3) ? p[3] : u"*"_q;
					const auto mark = p[2] + ':' + key;
					if (!id || loading->seen.contains(p[2] + u":*"_q)) {
						return;
					}
					if (p[1] == u"del"_q) {
						loading->seen.emplace(mark);
					} else if (p[1] == u"add"_q
						&& Index(key) >= 0
						&& loading->seen.emplace(mark).second) {
						loading->badges[id][Index(key)] = p.mid(4).join(':').left(64);
					}
				}, [&](const MTPDmessageService &m) {
					lastId = m.vid().v;
				}, [](const MTPDmessageEmpty &) {
				});
			}
		});
		if (lastId > 1 && page < 20) {
			Page(session, channel, lastId, loading, page + 1);
		} else {
			Finish(session, *loading);
		}
	}).send();
}

void Resolve(not_null<Main::Session*> session) {
	session->api().request(MTPcontacts_ResolveUsername(
		MTP_flags(0),
		MTP_string(u"HoneyGram_Badge"_q),
		MTP_string(QString())
	)).done([=](const MTPcontacts_ResolvedPeer &result) {
		result.match([&](const MTPDcontacts_resolvedPeer &data) {
			session->data().processUsers(data.vusers());
			session->data().processChats(data.vchats());
			const auto peer = session->data().peerLoaded(peerFromMTP(data.vpeer()));
			if (peer && peer->isBroadcast()) {
				Page(session, peer, 0, std::make_shared<Loading>(), 0);
			}
		});
	}).send();
}

// Telegram's default status emoji serve as icons until the channel sets them.
void Refresh(not_null<Main::Session*> session) {
	auto &state = Current();
	const auto now = crl::now();
	if (state.loaded && now - state.loaded < 300000) {
		return;
	}
	state.loaded = now;
	session->api().request(MTPaccount_GetDefaultEmojiStatuses(
		MTP_long(0)
	)).done([=](const MTPaccount_EmojiStatuses &result) {
		result.match([&](const MTPDaccount_emojiStatuses &data) {
			auto &list = Current().fallback;
			list.clear();
			for (const auto &status : data.vstatuses().v) {
				status.match([&](const MTPDemojiStatus &s) {
					list.push_back(uint64(s.vdocument_id().v));
				}, [](const auto &) {
				});
			}
		}, [](const auto &) {
		});
		Resolve(session);
	}).fail([=] {
		Resolve(session);
	}).send();
}

} // namespace

bool KeepDeleted() {
	return !QFile::exists(KeepOffPath());
}

void ToggleKeepDeleted() {
	if (KeepDeleted()) {
		auto file = QFile(KeepOffPath());
		if (!file.open(QIODevice::WriteOnly)) {
			return;
		}
	} else {
		QFile::remove(KeepOffPath());
	}
}

void MarkDeleted(not_null<const HistoryItem*> item) {
	Current().deleted.emplace(Key(item));
}

bool IsDeleted(not_null<const HistoryItem*> item) {
	return Current().deleted.contains(Key(item));
}

std::optional<Ui::BotVerifyDetails> Badge(not_null<UserData*> user) {
	// Not from inside user processing: the session may still be starting.
	const auto session = &user->session();
	if (!Current().loaded || crl::now() - Current().loaded > 300000) {
		crl::on_main(session, [=] { Refresh(session); });
	}
	const auto &badges = Current().badges;
	const auto found = badges.find(peerToUser(user->id).bare);
	if (found == badges.end()) {
		return std::nullopt;
	}
	return found->second;
}

void SendBadge(not_null<Main::Session*> session, uint64 userId, const QString &key) {
	const auto channel = session->data().peerByUsername(u"HoneyGram_Badge"_q);
	if (!channel) {
		Current().loaded = 0;
		Refresh(session);
		return;
	}
	auto message = Api::MessageToSend(
		Api::SendAction(session->data().history(channel)));
	message.textWithTags.text = key.isEmpty()
		? u"hg:del:%1"_q.arg(userId)
		: u"hg:add:%1:%2"_q.arg(userId).arg(key);
	session->api().sendMessage(std::move(message));
	Current().loaded = 0;
}

QString RegistrationYear(uint64 id) {
	// A rough guess: Telegram does not expose the date.
	return (id < 100000000ULL) ? u"2013–2014"_q
		: (id < 300000000ULL) ? u"2015–2016"_q
		: (id < 600000000ULL) ? u"2017–2018"_q
		: (id < 1200000000ULL) ? u"2019–2020"_q
		: (id < 5000000000ULL) ? u"2020–2021"_q
		: (id < 6000000000ULL) ? u"2021–2022"_q
		: (id < 7000000000ULL) ? u"2023"_q
		: (id < 8000000000ULL) ? u"2024"_q
		: u"2025+"_q;
}

namespace {

struct Track {
	int stickers = 0;
	int same = 0;
	QString last;
	std::vector<crl::time> times;
	MsgId seen = 0;
};

QVariant Get(const QString &key, const QVariant &fallback) {
	return QSettings(cWorkingDir() + u"tdata/honey.ini"_q, QSettings::IniFormat).value(key, fallback);
}

void Set(const QString &key, const QVariant &value) {
	QSettings(cWorkingDir() + u"tdata/honey.ini"_q, QSettings::IniFormat).setValue(key, value);
}

QString AllowKey(uint64 userId) {
	return u"allow/%1"_q.arg(userId);
}

} // namespace

bool AntiSpam() {
	return Get(u"antispam"_q, true).toBool();
}

void ToggleAntiSpam() {
	Set(u"antispam"_q, !AntiSpam());
}

bool SpamAllowed(uint64 userId) {
	return Get(AllowKey(userId), false).toBool();
}

void ToggleSpamAllowed(uint64 userId) {
	Set(AllowKey(userId), !SpamAllowed(userId));
}

// Private chats only. Contacts, bots and the exceptions list are never blocked.
void CheckSpam(HistoryItem *item) {
	if (!item || item->out() || item->isService() || !AntiSpam()) {
		return;
	}
	const auto user = item->history()->peer->asUser();
	if (!user || user->isSelf() || user->isContact() || user->isBot()) {
		return;
	}
	const auto id = uint64(peerToUser(user->id).bare);
	if (id == 777000 || id == kOwnerId || SpamAllowed(id)) {
		return;
	}
	static auto tracks = std::map<uint64, Track>();
	auto &track = tracks[id];
	if (item->id <= track.seen) {
		return;
	}
	track.seen = item->id;

	const auto media = item->media();
	const auto document = media ? media->document() : nullptr;
	track.stickers = (document && document->sticker()) ? track.stickers + 1 : 0;

	const auto text = item->originalText().text.trimmed();
	track.same = (!text.isEmpty() && text == track.last) ? track.same + 1 : 1;
	track.last = text;

	const auto now = crl::now();
	track.times.push_back(now);
	while (!track.times.empty() && now - track.times.front() > 10000) {
		track.times.erase(track.times.begin());
	}

	const auto link = text.contains(u"t.me/"_q)
		|| text.contains(u"http://"_q)
		|| text.contains(u"https://"_q);
	if (track.stickers >= 3 || track.same >= 3 || track.times.size() >= 8 || link) {
		const auto peer = item->history()->peer;
		const auto session = &peer->session();
		crl::on_main(session, [=] {
			session->api().blockedPeers().block(peer);
		});
	}
}

QString StyleName() {
	const auto style = Get(u"style"_q, 0).toInt();
	return (style == 1) ? u"жирный"_q
		: (style == 2) ? u"курсив"_q
		: (style == 3) ? u"моно"_q
		: u"обычный"_q;
}

void NextStyle() {
	Set(u"style"_q, (Get(u"style"_q, 0).toInt() + 1) % 4);
}

void ApplyStyle(TextWithTags &text) {
	const auto style = Get(u"style"_q, 0).toInt();
	if (style < 1 || style > 3
		|| text.text.isEmpty()
		|| text.text.startsWith('/')
		|| text.text.startsWith(u"hg:"_q)) {
		return;
	}
	const auto &tag = (style == 1)
		? Ui::InputField::kTagBold
		: (style == 2)
		? Ui::InputField::kTagItalic
		: Ui::InputField::kTagCode;
	// Text that already has its own formatting stays as typed.
	if (text.tags.isEmpty()) {
		text.tags.push_back({ 0, int(text.text.size()), tag });
	}
}

} // namespace HoneyGram
