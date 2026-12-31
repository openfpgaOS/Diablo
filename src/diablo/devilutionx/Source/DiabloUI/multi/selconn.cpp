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
	N_("Wi-Fi (ChisLink)"),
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
	vecConnItems.push_back(std::make_unique<UiListItem>(_(ConnectionNames[SELCONN_UDP]), SELCONN_UDP));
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

	UiInitList(SelconnFocus, SelconnSelect, SelconnEsc, vecSelConnDlg, true);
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
	switch (vecConnItems[value]->m_value) {
	case SELCONN_TCP:
		CopyUtf8(selconn_Description, _("All computers must be connected to a TCP-compatible network."), sizeof(selconn_Description));
		players = MAX_PLRS;
		break;
	case SELCONN_ZT:
		CopyUtf8(selconn_Description, _("All computers must be connected to the internet."), sizeof(selconn_Description));
		players = MAX_PLRS;
		break;
#ifdef OPENFPGAOS
	case SELCONN_UDP:
		CopyUtf8(selconn_Description, _("A ChisLink on the link port that knows your Wi-Fi. For consoles, and for PCs with the bridge program."), sizeof(selconn_Description));
		players = MAX_PLRS;
		break;
#endif
	case SELCONN_LOOPBACK:
		CopyUtf8(selconn_Description, _("Play by yourself with no network exposure."), sizeof(selconn_Description));
		players = 1;
		break;
	}

	CopyUtf8(selconn_MaxPlayers, fmt::format(fmt::runtime(_("Players Supported: {:d}")), players), sizeof(selconn_MaxPlayers));
	CopyUtf8(selconn_Description, WordWrapString(selconn_Description, DESCRIPTION_WIDTH), sizeof(selconn_Description));
}

#ifdef OPENFPGAOS
/** When a ChisLink was last seen. */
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
	of_wifi_info_t wifi;
	switch (of_wifi(1, &wifi)) {
	case OF_WIFI_ON:
		EndWifiWait({});
		return;
	case OF_WIFI_UNSUPPORTED:
		EndWifiWait(_("This core or its OS does not know the ChisLink."));
		return;
	case OF_WIFI_NO_ADAPTER:
		if (now - WifiAdapterSeen > 20000) {
			EndWifiWait(_("There is no ChisLink on the link port."));
			return;
		}
		ShowWifiState(_("Looking for the ChisLink..."));
		break;
	default:
		WifiAdapterSeen = now;
		ShowWifiState(_("Joining the Wi-Fi. This can take a minute, and a Bluetooth controller is off until then."));
		break;
	}
	if (now - WifiWaitStart > 60000)
		EndWifiWait(fmt::format(fmt::runtime(_("The ChisLink did not get into the Wi-Fi (error {:d}).")), wifi.error));
}
#endif

void SelconnSelect(int value)
{
	provider = vecConnItems[value]->m_value;
#ifdef OPENFPGAOS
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
			SelconnSelect(0);
#endif
	}
	SelconnFree();

	return selconn_ReturnValue;
}

} // namespace devilution
