#include <fmt/format.h>

#include "DiabloUI/diabloui.h"
#ifdef OPENFPGAOS
#include "DiabloUI/selok.h"
#include "of_udp.h"
#endif
#include "stores.h"
#include "storm/storm_net.hpp"
#include "utils/language.h"
#include "utils/utf8.hpp"

namespace devilution {

int provider;
const char *ConnectionNames[] {
	"ZeroTier",
	N_("Client-Server (TCP)"),
	N_("Offline"),
	N_("ChisLink (Wi-Fi)"), // and the other two, see SelconnSelect()
};

namespace {

char selconn_MaxPlayers[64];
char selconn_Description[256];
char selconn_Gateway[129];
bool selconn_ReturnValue = false;
bool selconn_EndMenu = false;
GameData *selconn_GameData;
#ifdef OPENFPGAOS
/** When the wait for the Wi-Fi began, or 0. */
uint32_t WifiWaitStart = 0;

/** What can be on the link port. The values in the list go on after SELCONN_UDP. */
struct LinkKind {
	const char *name;
	const char *needs;
	const char *looking;
	const char *missing;
	const char *joining;
	const char *failed;
};
constexpr LinkKind LinkKinds[] {
	{ N_("ChisLink (Wi-Fi)"),
	    N_("A ChisLink that knows your Wi-Fi. For consoles, and PCs with the bridge."),
	    N_("Looking for the ChisLink..."),
	    N_("There is no ChisLink on the link port."),
	    N_("Joining the Wi-Fi. This can take a minute, and a Bluetooth controller is off until then."),
	    N_("The ChisLink did not get into the Wi-Fi.") },
	{ N_("Link cable"),
	    N_("A Game Boy Advance link cable between two Pockets. Choose this on both."),
	    N_("Looking for the other Pocket..."),
	    N_("Something else than a link cable is on the link port."),
	    N_("Connecting to the other Pocket..."),
	    N_("The other Pocket did not answer.") },
	{ N_("Wireless adapter"),
	    N_("A Game Boy Advance Wireless Adapter on each Pocket. Choose this on all of them."),
	    N_("Looking for the wireless adapter..."),
	    N_("There is no wireless adapter on the link port."),
	    N_("Looking for other Pockets..."),
	    N_("The wireless adapter did not connect.") },
};
constexpr int LinkKindCount = sizeof(LinkKinds) / sizeof(LinkKinds[0]);
/** The chosen one, and its row in the list. */
int Link = 0;
int LinkRow = 0;
/** Until the player has chosen, what the OS found on the link port is offered. */
bool LinkChosen = false;

bool IsLink(int value)
{
	return value >= SELCONN_UDP && value < SELCONN_UDP + LinkKindCount;
}
#endif

std::vector<std::unique_ptr<UiListItem>> vecConnItems;
std::vector<std::unique_ptr<UiItemBase>> vecSelConnDlg;

#define DESCRIPTION_WIDTH 205

void SelconnEsc();
void SelconnFocus(int value);
void SelconnSelect(int value);

void SelconnLoad()
{
	LoadBackgroundArt("ui_art\\selconn");

#ifndef NONET
#ifndef DISABLE_ZERO_TIER
	vecConnItems.push_back(std::make_unique<UiListItem>(ConnectionNames[SELCONN_ZT], SELCONN_ZT));
#endif
#ifndef DISABLE_TCP
	vecConnItems.push_back(std::make_unique<UiListItem>(_(ConnectionNames[SELCONN_TCP]), SELCONN_TCP));
#endif
#endif
#ifdef OPENFPGAOS
	for (int i = 0; i < LinkKindCount; i++)
		vecConnItems.push_back(std::make_unique<UiListItem>(_(LinkKinds[i].name), SELCONN_UDP + i));
#endif
	vecConnItems.push_back(std::make_unique<UiListItem>(_(ConnectionNames[SELCONN_LOOPBACK]), SELCONN_LOOPBACK));

	UiAddBackground(&vecSelConnDlg);
	UiAddLogo(&vecSelConnDlg);

	const Point uiPosition = GetUIRectangle().position;

	SDL_Rect rect1 = { (Sint16)(uiPosition.x + 24), (Sint16)(Sint16)(uiPosition.y + 161), 590, 35 };
	vecSelConnDlg.push_back(std::make_unique<UiArtText>(_("Multi Player Game").data(), rect1, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiSilver, 3));

	SDL_Rect rect2 = { (Sint16)(uiPosition.x + 35), (Sint16)(uiPosition.y + 218), DESCRIPTION_WIDTH, 21 };
	vecSelConnDlg.push_back(std::make_unique<UiArtText>(selconn_MaxPlayers, rect2, UiFlags::FontSize12 | UiFlags::ColorUiSilverDark));

	SDL_Rect rect3 = { (Sint16)(uiPosition.x + 35), (Sint16)(uiPosition.y + 256), DESCRIPTION_WIDTH, 21 };
	vecSelConnDlg.push_back(std::make_unique<UiArtText>(_("Requirements:").data(), rect3, UiFlags::FontSize12 | UiFlags::ColorUiSilverDark));

	SDL_Rect rect4 = { (Sint16)(uiPosition.x + 35), (Sint16)(uiPosition.y + 275), DESCRIPTION_WIDTH, 66 };
	vecSelConnDlg.push_back(std::make_unique<UiArtText>(selconn_Description, rect4, UiFlags::FontSize12 | UiFlags::ColorUiSilverDark, 1, 16));

	SDL_Rect rect5 = { (Sint16)(uiPosition.x + 30), (Sint16)(uiPosition.y + 356), 220, 31 };
	vecSelConnDlg.push_back(std::make_unique<UiArtText>(_("no gateway needed").data(), rect5, UiFlags::AlignCenter | UiFlags::FontSize24 | UiFlags::ColorUiSilver, 0));

	SDL_Rect rect6 = { (Sint16)(uiPosition.x + 35), (Sint16)(uiPosition.y + 393), DESCRIPTION_WIDTH, 21 };
	vecSelConnDlg.push_back(std::make_unique<UiArtText>(selconn_Gateway, rect6, UiFlags::AlignCenter | UiFlags::FontSize12 | UiFlags::ColorUiSilverDark));

	SDL_Rect rect7 = { (Sint16)(uiPosition.x + 300), (Sint16)(uiPosition.y + 211), 295, 33 };
	vecSelConnDlg.push_back(std::make_unique<UiArtText>(_("Select Connection").data(), rect7, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiSilver, 3));

	SDL_Rect rect8 = { (Sint16)(uiPosition.x + 16), (Sint16)(uiPosition.y + 427), 250, 35 };
	vecSelConnDlg.push_back(std::make_unique<UiArtTextButton>(_("Change Gateway"), nullptr, rect8, UiFlags::AlignCenter | UiFlags::VerticalCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold | UiFlags::ElementHidden));

	vecSelConnDlg.push_back(std::make_unique<UiList>(vecConnItems, vecConnItems.size(), uiPosition.x + 305, (uiPosition.y + 256), 285, 26, UiFlags::AlignCenter | UiFlags::FontSize12 | UiFlags::VerticalCenter | UiFlags::ColorUiGoldDark));

	SDL_Rect rect9 = { (Sint16)(uiPosition.x + 299), (Sint16)(uiPosition.y + 427), 140, 35 };
	vecSelConnDlg.push_back(std::make_unique<UiArtTextButton>(_("OK"), &UiFocusNavigationSelect, rect9, UiFlags::AlignCenter | UiFlags::VerticalCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));

	SDL_Rect rect10 = { (Sint16)(uiPosition.x + 454), (Sint16)(uiPosition.y + 427), 144, 35 };
	vecSelConnDlg.push_back(std::make_unique<UiArtTextButton>(_("Cancel"), &UiFocusNavigationEsc, rect10, UiFlags::AlignCenter | UiFlags::VerticalCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));

	size_t row = 0;
#ifdef OPENFPGAOS
	const int found = LinkChosen ? OF_NET_CHISLINK + Link : of_wifi(OF_NET_FOUND, nullptr);
	for (size_t i = 0; i < vecConnItems.size(); i++) {
		if (found >= OF_NET_CHISLINK && vecConnItems[i]->m_value == SELCONN_UDP + found - OF_NET_CHISLINK)
			row = i;
	}
#endif
	UiInitList(SelconnFocus, SelconnSelect, SelconnEsc, vecSelConnDlg, true, nullptr, nullptr, row);
}

void SelconnFree()
{
	ArtBackground = std::nullopt;

	vecConnItems.clear();

	vecSelConnDlg.clear();
}

void SelconnEsc()
{
	selconn_ReturnValue = false;
	selconn_EndMenu = true;
}

void SelconnFocus(int value)
{
#ifdef OPENFPGAOS
	WifiWaitStart = 0; // the player has moved on
#endif
	int players = MAX_PLRS;
#ifdef OPENFPGAOS
	const int kind = vecConnItems[value]->m_value;
	if (IsLink(kind)) {
		CopyUtf8(selconn_Description, _(LinkKinds[kind - SELCONN_UDP].needs), sizeof(selconn_Description));
		if (kind - SELCONN_UDP + OF_NET_CHISLINK == OF_NET_CABLE)
			players = 2;
	} else
#endif
	switch (vecConnItems[value]->m_value) {
	case SELCONN_TCP:
		CopyUtf8(selconn_Description, _("All computers must be connected to a TCP-compatible network."), sizeof(selconn_Description));
		players = MAX_PLRS;
		break;
	case SELCONN_ZT:
		CopyUtf8(selconn_Description, _("All computers must be connected to the internet."), sizeof(selconn_Description));
		players = MAX_PLRS;
		break;
	case SELCONN_LOOPBACK:
		CopyUtf8(selconn_Description, _("Play by yourself with no network exposure."), sizeof(selconn_Description));
		players = 1;
		break;
	}

	CopyUtf8(selconn_MaxPlayers, fmt::format(fmt::runtime(_("Players Supported: {:d}")), players), sizeof(selconn_MaxPlayers));
	CopyUtf8(selconn_Description, WordWrapString(selconn_Description, DESCRIPTION_WIDTH), sizeof(selconn_Description));
}

#ifdef OPENFPGAOS
/** When there was last something on the link port. */
uint32_t WifiAdapterSeen;
bool WifiSelected = false;

void ShowWifiState(string_view text)
{
	CopyUtf8(selconn_Description, WordWrapString(text, DESCRIPTION_WIDTH), sizeof(selconn_Description));
}

void EndWifiWait(string_view problem)
{
	WifiWaitStart = 0;
	if (problem.empty()) {
		WifiSelected = true;
		return;
	}
	const std::string message { problem };
	SelconnFree();
	UiSelOkDialog(_("Multi Player Game").data(), message.c_str(), false);
	SelconnLoad();
}

/**
 * The OS may have to let go of a Bluetooth controller before the ChisLink can
 * join the Wi-Fi, so this takes up to a minute. The menu goes on meanwhile.
 */
void UpdateWifiWait()
{
	if (WifiWaitStart == 0)
		return;
	const uint32_t now = SDL_GetTicks();
	const LinkKind &kind = LinkKinds[Link];
	of_wifi_info_t wifi;
	switch (of_wifi(OF_NET_CHISLINK + Link, &wifi)) {
	case OF_WIFI_ON:
		EndWifiWait({});
		return;
	case OF_WIFI_UNSUPPORTED:
		EndWifiWait(_("This core or its OS cannot do that."));
		return;
	case OF_WIFI_NO_ADAPTER:
		if (now - WifiAdapterSeen > 20000) {
			EndWifiWait(_(kind.missing));
			return;
		}
		ShowWifiState(_(kind.looking));
		break;
	default:
		WifiAdapterSeen = now;
		ShowWifiState(_(kind.joining));
		break;
	}
	if (now - WifiWaitStart > 60000)
		EndWifiWait(wifi.error == 0 ? std::string(_(kind.failed)) : fmt::format(fmt::runtime(_("{:s} Error {:d}.")), _(kind.failed), wifi.error));
}
#endif

void SelconnSelect(int value)
{
	provider = vecConnItems[value]->m_value;
#ifdef OPENFPGAOS
	if (IsLink(provider)) {
		Link = provider - SELCONN_UDP;
		LinkRow = value;
		LinkChosen = true;
		provider = SELCONN_UDP;
		ConnectionNames[SELCONN_UDP] = LinkKinds[Link].name;
	}
	if (provider == SELCONN_UDP && !WifiSelected) {
		if (WifiWaitStart == 0)
			WifiWaitStart = WifiAdapterSeen = SDL_GetTicks();
		return;
	}
	WifiSelected = false;
	WifiWaitStart = 0;
#endif

	SelconnFree();
	selconn_EndMenu = SNetInitializeProvider(provider, selconn_GameData);
	SelconnLoad();
}

} // namespace

bool UiSelectProvider(GameData *gameData)
{
	selconn_GameData = gameData;
	SelconnLoad();

	selconn_ReturnValue = true;
	selconn_EndMenu = false;
#ifdef OPENFPGAOS
	WifiWaitStart = 0;
	WifiSelected = false;
#endif
	while (!selconn_EndMenu) {
		UiClearScreen();
		UiPollAndRender();
#ifdef OPENFPGAOS
		UpdateWifiWait();
		if (WifiSelected)
			SelconnSelect(LinkRow);
#endif
	}
	SelconnFree();

	return selconn_ReturnValue;
}

} // namespace devilution
