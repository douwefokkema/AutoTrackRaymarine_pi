/******************************************************************************
 *
 * Project:  OpenCPN
 * Purpose:  AutoTrackRaymarine Plugin
 * Author:   Douwe Fokkema
 *
 ***************************************************************************
 *   Copyright (C) 2019 by Douwe Fokkema                                   *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 3 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301,  USA.         *
 ***************************************************************************
 */

#include "AutoTrackRaymarine_pi.h"
#include "AutotrackInfoUI.h"
#include "Info.h"
#include "PreferencesDialog.h"
#include "ErrorDialog.h"
#include "icons.h"
#include <wx/stdpaths.h>

#define TURNRATE 20.  // turnrate per second

int g_verbose;

double heading_resolve(double degrees, double offset = 0) {
  while (degrees < offset - 180.) degrees += 360.;
  while (degrees >= offset + 180.) degrees -= 360.;
  return degrees;
}

// the class factories, used to create and destroy instances of the PlugIn

extern "C" DECL_EXP opencpn_plugin* create_pi(void* ppimgr) {
  return new AutoTrackRaymarine_pi(ppimgr);
}

extern "C" DECL_EXP void destroy_pi(opencpn_plugin* p) { delete p; }

#include "icons.h"
//-----------------------------------------------------------------------------
//
//    AutoTrackRaymarine PlugIn Implementation
//
//-----------------------------------------------------------------------------

AutoTrackRaymarine_pi::AutoTrackRaymarine_pi(void* ppimgr)
    : opencpn_plugin_120(ppimgr) {
  // Create the PlugIn icons
  initialize_images();

  // Create the PlugIn icons  -from shipdriver
  // loads png file for the listing panel icon
  wxFileName fn;
  auto path = GetPluginDataDir("AutoTrackRaymarine_pi");
  fn.SetPath(path);
  fn.AppendDir("data");
  fn.SetFullName("tracking_panel.png");

  path = fn.GetFullPath();

  wxInitAllImageHandlers();
  wxLogDebug(wxString("Using icon path: ") + path);
  if (!wxImage::CanRead(path)) {
    wxLogDebug("Initiating image handlers.");
    wxInitAllImageHandlers();
  }
  wxImage panelIcon(path);
  if (panelIcon.IsOk())
    m_panelBitmap = wxBitmap(panelIcon);
  else
    wxLogWarning("AutoTrackRaymarine panel icon has NOT been loaded");
  // End of from Shipdrive

  m_info_dialog = NULL;
  m_PreferencesDialog = NULL;
  m_pdeficon = new wxBitmap(*_img_AutoTrackRaymarine);
  m_initialized = false;
}

//---------------------------------------------------------------------------------------------------------
//
//          PlugIn initialization and de-init
//
//---------------------------------------------------------------------------------------------------------

int AutoTrackRaymarine_pi::Init(void) {
  AddLocaleCatalog(PLUGIN_CATALOG_NAME);

  // Read Config
  wxFileConfig* pConf = GetOCPNConfigObject();
  pConf->SetPath(_T("/Settings/AutoTrackRaymarine"));

  m_heading_set = false;
  g_verbose = 0;
  m_arrival = false;
  m_XTE = 0.;
  m_BTW = 0.;
  m_DTW = 0.;
  m_var = 0.;
  m_XTE_P = 0.;
  m_XTE_I = 0.;
  m_XTE_D = 0.;
  m_arrival_radius = 50.;  // meters default value
  m_wp_loop = 0;
  m_wp_loop_max = 0;
  m_pilot_heading = -1.;  // target heading of pilot in auto mode
  m_vessel_heading = nan("");
  m_pilot_seen = false;
  m_variation_seen = false;
  m_PreferencesDialog = NULL;
  m_info_dialog = NULL;
  m_ErrorDialog = NULL;
  SetStandby();
  m_delayed_heading = -1.;
  m_activation_busy = false;

  // Mode
  preferences& p = m_prefs;
  pConf->Read(wxT("VerboseLog"), &g_verbose, 0);
  if (g_verbose > 1) g_verbose = 1;
  p.max_angle = pConf->Read("MaxAngle", 30.);
  p.sensitivity = pConf->Read("Sensitivity", 100.);
  wxString temp;
  pConf->Read(wxT("P_Factor"), &temp, P_FACTOR);
  temp.ToDouble(&p.p_factor);
  pConf->Read(wxT("I_Factor"), &temp, I_FACTOR);
  temp.ToDouble(&p.i_factor);
  pConf->Read(wxT("D_Factor"), &temp, D_FACTOR);
  temp.ToDouble(&p.d_factor);
  ShowInfoDialog();
  m_XTE_refreshed = false;
  m_route_active = false;
  m_pilot_heading = -1.;  // undefined, heading to steer of pilot, true degrees
  m_vessel_heading =
      nan("");      // current heading of vessel according to pilot, undefined
  m_XTE = 100000.;  // undefined
  m_origin_to_dest = -1.;

  //    This PlugIn needs a toolbar icon

#ifdef PLUGIN_USE_SVG
  m_tool_id = InsertPlugInToolSVG(
      _T( "AutoTrackRaymarine" ), _svg_tracking, _svg_tracking_toggled,
      _svg_tracking_toggled, wxITEM_NORMAL, _("Tracking"),
      _T( "Track Following for Raymarine Evolution Pilots" ), NULL,
      TRACKING_TOOL_POSITION, 0, this);
#else
  m_tool_id = InsertPlugInTool(
      _T(""), _img_AutoTrackRaymarine, _img_AutoTrackRaymarine, wxITEM_NORMAL,
      _("AutoTrackRaymarine"), _T(""), NULL, TRACKING_TOOL_POSITION, 0, this);
#endif

  SetStandby();
  wxMenu dummy_menu;

  wxMenuItem* mi1 =
      new wxMenuItem(&dummy_menu, -1, _("Show AutoTrackRaymarine Preferences"));

#ifdef __WXMSW__
  wxFont* qFont = OCPNGetFont(_("Menu"), 10);
  mi1->SetFont(*qFont);
#endif

  m_context_menu_show_id = AddCanvasContextMenuItem(mi1, this);
  SetCanvasContextMenuItemViz(m_context_menu_show_id, true);

  m_initialized = true;

  // initialize NavMsg listeners
  //-----------------------------

  // Heading PGN 127250
  wxDEFINE_EVENT(EVT_N2K_127250, ObservedEvt);
  NMEA2000Id id_127250 = NMEA2000Id(127250);
  listener_127250 = std::move(GetListener(id_127250, EVT_N2K_127250, this));
  Bind(EVT_N2K_127250, [&](ObservedEvt ev) { HandleN2K_127250(ev); });

  // Pilot heading
  wxDEFINE_EVENT(EVT_N2K_65360, ObservedEvt);
  NMEA2000Id id_65360 = NMEA2000Id(65360);
  listener_65360 = std::move(GetListener(id_65360, EVT_N2K_65360, this));
  Bind(EVT_N2K_65360, [&](ObservedEvt ev) { HandleN2K_65360(ev); });

  // Set Set pilot heading or set auto/standby
  wxDEFINE_EVENT(EVT_N2K_126208, ObservedEvt);
  NMEA2000Id id_126208 = NMEA2000Id(126208);
  listener_126208 = std::move(GetListener(id_126208, EVT_N2K_126208, this));
  Bind(EVT_N2K_126208, [&](ObservedEvt ev) { HandleN2K_126208(ev); });

  // From EV1 (204) indicating auto or standby state
  wxDEFINE_EVENT(EVT_N2K_126720, ObservedEvt);
  NMEA2000Id id_126720 = NMEA2000Id(126720);
  listener_126720 = std::move(GetListener(id_126720, EVT_N2K_126720, this));
  Bind(EVT_N2K_126720, [&](ObservedEvt ev) { HandleN2K_126720(ev); });

  // Vessel heading, proprietary
  wxDEFINE_EVENT(EVT_N2K_65359, ObservedEvt);
  NMEA2000Id id_65359 = NMEA2000Id(65359);
  listener_65359 = std::move(GetListener(id_65359, EVT_N2K_65359, this));
  Bind(EVT_N2K_65359, [&](ObservedEvt ev) { HandleN2K_65359(ev); });

  bool found_handle = false;
  for (const auto& handle : GetActiveDrivers()) {
    const auto& attributes = GetAttributes(handle);
    if (attributes.find("protocol") == attributes.end()) continue;
    LOG_VERBOSE(wxT("handle proto %s"), attributes.at("protocol"));
    if (attributes.at("protocol") == "nmea2000") {
      m_handleN2k = handle;
      found_handle = true;
      break;
    }
  }
  if (!found_handle) LOG_VERBOSE(wxT("nmea2000 handle not found"));
  std::vector<int> pgn_list = {127250, 126208};
  CommDriverResult xx = RegisterTXPGNs(m_handleN2k, pgn_list);

  LOG_INFO(wxT("AutoTrackRaymarine version %i.%i.%i-%i"),
           GetPlugInVersionMajor(), GetPlugInVersionMinor(),
           GetPlugInVersionPatch(), GetPlugInVersionTweak());

  return (WANTS_OVERLAY_CALLBACK | WANTS_OPENGL_OVERLAY_CALLBACK |
          WANTS_CURSOR_LATLON | WANTS_NMEA_SENTENCES | WANTS_NMEA_EVENTS |
          WANTS_AIS_SENTENCES | WANTS_PLUGIN_MESSAGING | WANTS_PREFERENCES |
          WANTS_CONFIG);
}

// wxBitmap* AutoTrackRaymarine_pi::GetPlugInBitmap() { return m_pdeficon; }

wxString AutoTrackRaymarine_pi::GetCommonName() {
  return _T(PLUGIN_COMMON_NAME);
}
int AutoTrackRaymarine_pi::GetAPIVersionMajor() {
  return OCPN_API_VERSION_MAJOR;
}
int AutoTrackRaymarine_pi::GetAPIVersionMinor() {
  return OCPN_API_VERSION_MINOR;
}
wxString AutoTrackRaymarine_pi::GetShortDescription() {
  return _(PLUGIN_SHORT_DESCRIPTION);
}
wxString AutoTrackRaymarine_pi::GetLongDescription() {
  return _(PLUGIN_LONG_DESCRIPTION);
}
int AutoTrackRaymarine_pi::GetPlugInVersionMajor() {
  return PLUGIN_VERSION_MAJOR;
}
int AutoTrackRaymarine_pi::GetPlugInVersionMinor() {
  return PLUGIN_VERSION_MINOR;
}
int AutoTrackRaymarine_pi::GetPlugInVersionPatch() {
  return PLUGIN_VERSION_PATCH;
}
int AutoTrackRaymarine_pi::GetPlugInVersionTweak() {
  return PLUGIN_VERSION_TWEAK;
}

wxBitmap* AutoTrackRaymarine_pi::GetPlugInBitmap() { return &m_panelBitmap; }

// wxBitmap *AutoTrackRaymarine_pi::GetPlugInBitmap() { return m_pdeficon; }

void AutoTrackRaymarine_pi::SetPilotSeen(bool seen) { m_pilot_seen = seen; };

void AutoTrackRaymarine_pi::OnContextMenuItemCallback(int id) {
  if (id == m_context_menu_show_id) {
    ShowPreferencesDialog(GetOCPNCanvasWindow());
  }
}

void AutoTrackRaymarine_pi::OnToolbarToolCallback(int id) {
  if (!m_initialized) {
    return;
  }
  if (m_info_dialog->IsShown()) {
    m_info_dialog->Hide();
  } else {
    m_info_dialog->Show();
  }
}

bool AutoTrackRaymarine_pi::DeInit(void) {
  // No logging here, will crash OpenCPN in DoLogRecord because of illegal
  // pointer to file
  if (!m_initialized) return true;
  if (m_PreferencesDialog) {
    delete m_PreferencesDialog;
    m_PreferencesDialog = NULL;
  }
  RemovePlugInTool(m_leftclick_tool_id);

  // save config
  wxFileConfig* pConf = GetOCPNConfigObject();
  pConf->SetPath(_T("/Settings/AutoTrackRaymarine"));
  pConf->Write(wxT("VerboseLog"), g_verbose);

  if (m_info_dialog) {
    wxPoint p = m_info_dialog->GetPosition();
    pConf->Write("PosX", p.x);
    pConf->Write("PosY", p.y);
    delete m_info_dialog;
    m_info_dialog = NULL;
  }

  if (m_ErrorDialog) {
    delete m_ErrorDialog;
    m_ErrorDialog = NULL;
  }

  preferences& p = m_prefs;
  pConf->Write(wxT("MaxAngle"), p.max_angle);
  pConf->Write(wxT("Sensitivity"), p.sensitivity);
  pConf->Write(wxT("P_Factor"), p.p_factor);
  pConf->Write(wxT("I_Factor"), p.i_factor);
  pConf->Write(wxT("D_Factor"), p.d_factor);
  m_initialized = false;

  if (m_PreferencesDialog) {
    delete m_PreferencesDialog;
    m_PreferencesDialog = NULL;
  }

  return true;
}

// Vessel heading, standard NMEA2000
void AutoTrackRaymarine_pi::HandleN2K_127250(ObservedEvt ev) {
  NMEA2000Id id_127250(127250);
  std::vector<uint8_t> msg = GetN2000Payload(id_127250, ev);
  double p_h =
      ((unsigned int)msg[14] + 256 * (unsigned int)msg[15]) * 360. / PI / 20000;
  m_vessel_heading = p_h + m_var;
  MOD_ANGLE(m_vessel_heading);
}

// 65360 Autopilot heading. From pilot. Transmitted only when pilot is Auto.
void AutoTrackRaymarine_pi::HandleN2K_65360(ObservedEvt ev) {
  NMEA2000Id id_65360(65360);
  double p_h;
  std::vector<uint8_t> msg = GetN2000Payload(id_65360, ev);
  if (m_pilot_state == STANDBY) {
    SetAuto();
  }
  p_h =
      ((unsigned int)msg[18] + 256 * (unsigned int)msg[19]) * 360. / PI / 20000;
  m_pilot_heading = p_h + m_var;  // received heading is magnetic
  MOD_ANGLE(m_pilot_heading);
}

// case 126208: // if length is 28: command to set to standby or auto
//  if length is 25: command to set to heading
// heading = ((unsigned int)msg[12] + 256 * (unsigned int)msg[13]) * 360.
// / PI / 20000;
void AutoTrackRaymarine_pi::HandleN2K_126208(ObservedEvt ev) {
  NMEA2000Id id_126208(126208);
  std::vector<uint8_t> msg = GetN2000Payload(id_126208, ev);
  int msgLen = msg.size();
  // msg[7] is n2K source address
  if (msgLen == 28) {  // should be the heading command
    // field 5 is the address of origin (wrong!)
    /*if (msg[5] != NGT1ADDRESS
        && m_pilot_state
            == TRACKING)*/
    // if we did not send the heading command ourselves, switch to AUTO
    SetAuto();  // if the user presses a +/- 1 or 10 pi we will switch from
                // Tracking to Auto
    // wxLogMessage(wxT("     #received message 126208  len= %i \n"), msgLen);
    /*wxLogMessage(
        wxT("%0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x, "
            "%0x, "
            "%0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x,%0x, %0x, %0x, %0x \n"),
        msg[0], msg[1], msg[2], msg[3], msg[4], msg[5], msg[6], msg[7],
        msg[8], msg[9], msg[10], msg[11], msg[12], msg[13], msg[14],
        msg[15], msg[16], msg[17], msg[18], msg[19], msg[20], msg[21],
        msg[22], msg[23], msg[24]);*/
  }

  if (msgLen == 31) {  //    messages that originate from a keystroke auto
                       //     / standly
    // wxLogMessage(wxT("AutoTrackRaymarine_pi: length 31, f23=%0x, f24=%0x, "
    //                  "f25=%0x, f26=%0x, f27=%0x, f28=%0x, f29=%0x, len=%i"),
    //     msg[23], msg[24], msg[25], msg[26], msg[27], msg[28], msg[29],
    //     msgLen);
    if (msg[25] == 0x00 && m_pilot_state != STANDBY) {
      SetStandby();
      m_pilot_heading = -1.;  // undefined
    }
    if (msg[25] == 0x40) {  // AUTO
      if (m_pilot_state == STANDBY) {
        SetAuto();
      } else {
        if (m_route_active) {
          SetTracking();
        }
      }
    }
  }
}

// case 126720: // message from EV1 (204) indicating auto or standby state

void AutoTrackRaymarine_pi::HandleN2K_126720(ObservedEvt ev) {
  NMEA2000Id id_126720(126720);
  std::vector<uint8_t> msg = GetN2000Payload(id_126720, ev);
  int msgLen = msg.size();
  if (msgLen != 27) {
    return;
  }
  SetPilotSeen(true);
  /*wxLogMessage(wxT("%0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x,
    %0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x, %0x,%0x, %0x, %0x, %0x \n"),
    msg[0], msg[1], msg[2], msg[3], msg[4], msg[5], msg[6], msg[7], msg[8],
    msg[9], msg[10], msg[11], msg[12], msg[13], msg[14], msg[15], msg[16],
    msg[17], msg[18], msg[19], msg[20], msg[21], msg[22], msg[23], msg[24]);*/

  if (msg[21] == 0x40 && m_pilot_state != STANDBY) {
    SetStandby();
  }
  if (msg[21] == 0x42) {  // AUTO
    if (m_pilot_state == STANDBY) {
      SetAuto();
    }
  }
}

//  heading all the time
void AutoTrackRaymarine_pi::HandleN2K_65359(ObservedEvt ev) {
  NMEA2000Id id_65359(65359);
  std::vector<uint8_t> msg = GetN2000Payload(id_65359, ev);
  m_vessel_heading = (((unsigned int)msg[18] + 256 * (unsigned int)msg[19]) *
                      360. / PI / 20000) +
                     m_var;
  MOD_ANGLE(m_vessel_heading);
  SetPilotSeen(true);
}

void AutoTrackRaymarine_pi::ShowPreferencesDialog(wxWindow* parent) {
  if (NULL == m_PreferencesDialog)
    m_PreferencesDialog = new PreferencesDialog(GetOCPNCanvasWindow(), *this);
  m_PreferencesDialog->Show(true);
}

bool AutoTrackRaymarine_pi::RenderOverlay(wxDC& dc, PlugIn_ViewPort* vp) {
  if (!m_initialized) {
    return true;
  }
  if (!m_variation_seen) {
    ShowErrorDialog();
    DisplayErrorText(_("No variation\n Activate WMM plugin"));
  }
  if (m_info_dialog) {
    m_info_dialog->UpdateInfo();
  }
  return true;
}

void AutoTrackRaymarine_pi::DisplayErrorText(wxString xx) {
  if (m_ErrorDialog) m_ErrorDialog->DisplayText1(xx);
}

bool AutoTrackRaymarine_pi::RenderGLOverlay(wxGLContext* pcontext,
                                            PlugIn_ViewPort* vp) {
  if (!m_initialized) {
    return true;
  }
  if (!m_variation_seen) {
    ShowErrorDialog();
    DisplayErrorText(_("no variation\n Activate WMM plugin"));
  }

  if (m_info_dialog) {
    m_info_dialog->UpdateInfo();
  }
  return true;
}

void AutoTrackRaymarine_pi::ShowInfoDialog() {
  if (!m_info_dialog) {
    wxFileConfig* pConf = GetOCPNConfigObject();
    pConf->SetPath(_T("/Settings/AutoTrackRaymarine"));
    wxPoint pos(pConf->Read("PosX", 0L), pConf->Read("PosY", 50));

    m_info_dialog = new InfoDialog(GetOCPNCanvasWindow(), this);
    m_info_dialog->SetPosition(pos);
    m_info_dialog->EnableHeadingButtons(false);
    m_info_dialog->EnableTrackButton(false);

    int major = GetPlugInVersionMajor();
    int minor = GetPlugInVersionMinor();
    int patch = GetPlugInVersionPatch();
    int tweak = GetPlugInVersionTweak();
    wxString label;
    label.Printf(_("AutoTrackRaymarine v%i.%i.%i-%i"), major, minor, patch,
                 tweak);
    m_info_dialog->SetLabel(label);
    wxSize sz = m_info_dialog->GetSize();
    m_info_dialog->Show();
  }
}

void AutoTrackRaymarine_pi::ShowPreferences() {
  if (!m_PreferencesDialog) {
    m_PreferencesDialog = new PreferencesDialog(GetOCPNCanvasWindow(), *this);
    wxIcon icon;
    icon.CopyFromBitmap(*_img_AutoTrackRaymarine);
    m_PreferencesDialog->SetIcon(icon);
  }
  m_PreferencesDialog->Show();
}

void AutoTrackRaymarine_pi::ShowErrorDialog() {
  if (!m_ErrorDialog) {
    m_ErrorDialog = new ErrorDialog(GetOCPNCanvasWindow(), this);
  }
  m_ErrorDialog->Show();
}

void AutoTrackRaymarine_pi::HideErrorDialog() {
  if (!m_ErrorDialog) {
    return;
  }
  m_ErrorDialog->Hide();
}

wxString AutoTrackRaymarine_pi::StandardPath() {
  wxStandardPathsBase& std_path = wxStandardPathsBase::Get();
  wxString s = wxFileName::GetPathSeparator();

#if defined(__WXMSW__)
  wxString stdPath = std_path.GetConfigDir();
#elif defined(__WXGTK__) || defined(__WXQT__)
  wxString stdPath = std_path.GetUserDataDir();
#elif defined(__WXOSX__)
  wxString stdPath = (std_path.GetUserConfigDir() + s + _T("opencpn"));
#endif

  stdPath += s + _T("plugins");
  if (!wxDirExists(stdPath)) wxMkdir(stdPath);

  stdPath += s + _T("AutoTrackRaymarine");

#ifdef __WXOSX__
  // Compatibility with pre-OCPN-4.2; move config dir to
  // ~/Library/Preferences/opencpn if it exists
  wxString oldPath =
      (std_path.GetUserConfigDir() + s + _T("plugins") + s + _T("weatherfax"));
  if (wxDirExists(oldPath) && !wxDirExists(stdPath)) {
    wxLogMessage("weatherfax_pi: moving config dir %s to %s", oldPath, stdPath);
    wxRenameFile(oldPath, stdPath);
  }
#endif

  if (!wxDirExists(stdPath)) wxMkdir(stdPath);

  stdPath += s;  // is this necessary?
  return stdPath;
}

void AutoTrackRaymarine_pi::SetPositionFixEx(PlugIn_Position_Fix_Ex& pfix) {
  m_var = pfix.Var;
  if (!isnan(m_var)) {
    if (!m_variation_seen) {
      HideErrorDialog();
    }
    m_variation_seen = true;
  }
  m_sog = pfix.Sog;
  if (isnan(m_sog)) {
    m_sog = 6.;  // default value
  }
  double lat = pfix.Lat;
  double lon = pfix.Lon;
  LOG_VERBOSE(wxString("lat= %f, lon= %f"), lat, lon);
}

void AutoTrackRaymarine_pi::SetActiveLegInfo(Plugin_Active_Leg_Info& leg_info) {
  m_XTE = leg_info.Xte * 1852.;  // all in meters
  if (isnan(m_XTE)) {
    m_XTE = 0.;
    LOG_VERBOSE(wxString("AutoTrackRaymarine_pi: m_XTE is NaN"));
  }
  if (m_XTE > -0.001 && m_XTE < 0.001) m_XTE = 0.;
  m_XTE_refreshed = true;
  m_route_active =
      true;  // when SetActiveLegInfo is called a route must be active
  if (!isnan(leg_info.Btw)) {
    m_BTW = leg_info.Btw;
  }
  if (!isnan(leg_info.Dtw)) {
    m_DTW = leg_info.Dtw * 1852.;  // all in meters
  }
  m_next_wp = leg_info.wp_name;

  /*if (leg_info.arrival) {
    m_arrival = true;
  }*/
  // calculate bearing origin to destination
  double delta = 360. * asin(m_XTE / m_DTW) / (2. * PI);
  double prev_origin_to_dest = m_origin_to_dest;
  m_origin_to_dest = m_BTW - delta;
  MOD_ANGLE(m_origin_to_dest);
  if (prev_origin_to_dest != -1.) {
    m_heading_change = m_origin_to_dest - prev_origin_to_dest;
    MOD_ANGLE(m_heading_change);
  } else {
    m_heading_change = 0.;
  }
  LOG_VERBOSE(_("nextwp= %s, m_BTW= %f, m_DTW= %f, m_XTE= %f, arrv= %i, "
                "todest= %f, hchange= %f, sensi= %f, maxangle= %f"),
              m_next_wp, m_BTW, m_DTW, m_XTE, leg_info.arrival,
              m_origin_to_dest, m_heading_change, m_prefs.sensitivity,
              m_prefs.max_angle);
  Compute();
}

// void AutoTrackRaymarine_pi::SetNMEASentence(wxString& sentence) {
//   m_NMEA0183 << sentence;
//   if (m_NMEA0183.PreParse()) {
//     //wxLogMessage(_("received %s"), sentence);
//     if (m_NMEA0183.LastSentenceIDReceived == _T("APB") && m_NMEA0183.Parse())
//     {
//       //wxLogMessage(_("received2"));
//     }
//   }
// }

// Check and adjest arrival radius for all wp's in the active route
void AutoTrackRaymarine_pi::CheckAndUpdateArrivalRadius() {
  wxString activeRouteGUID = GetActiveRouteGUID();
  if (activeRouteGUID.IsEmpty()) {
    return;  // Geen actieve route
  }
  if (m_activation_busy == true) return;

  m_activation_busy = true;

  std::unique_ptr<PlugIn_Route_ExV2> active_route =
      GetRouteExV2_Plugin(activeRouteGUID);
  if (!active_route || !active_route->pWaypointList) {
    m_activation_busy = false;
    return;
  }

  int current_index = 0;
  PlugIn_Waypoint_ExV2* previous_wp = 0;
  PlugIn_Waypoint_ExV2* wp = 0;
  bool skip_message = false;

  for (auto it = active_route->pWaypointList->begin();
       it != active_route->pWaypointList->end(); ++it, ++current_index) {
    previous_wp = wp;
    wp = *it;
    
    double bearing = 0.0;
    double distNM = 0.0;
    if (wp != 0 && previous_wp != 0) {  // check arrival radius
      DistanceBearingMercator_Plugin(
          wp->m_lat, wp->m_lon,  // destination
          previous_wp->m_lat,
          previous_wp->m_lon,  // start, previous point
          &bearing, &distNM);

      if (wp->m_WaypointArrivalRadius > distNM * 0.2 &&
          wp->m_WaypointArrivalRadius > 0.00501) {  // .005 is lower margin of arrival radius
        if (!skip_message) {
          int ret = OCPNMessageBox_PlugIn(
              GetOCPNCanvasWindow(), _("Large ArrivalRadius will be changed"),
              _("Attention"), wxOK | wxCANCEL);
          if (ret == 5100) {
            skip_message = true;
          } else {
            break;
          }
        }
        double old_arrival_radius = wp->m_WaypointArrivalRadius;
        wp->m_WaypointArrivalRadius = distNM * 0.2;
        if (wp->m_WaypointArrivalRadius < 0.005) {  // lower limit in arrival radius
          wp->m_WaypointArrivalRadius = 0.005;
        }
        if (UpdateSingleWaypointExV2(wp)) {
          // RequestRefresh(GetOCPNCanvasWindow());  // required?, assume not, nothing in display changes
          LOG_INFO(wxT("ArrivalRadius updated, WPname=%s, leg=%f nm, old "
                       "ArrivalRadius=%f, new ArrivalRadius=%f"),
                   wp->m_MarkName, distNM, old_arrival_radius,
                   wp->m_WaypointArrivalRadius);
        }
      }
    }
  }
  m_activation_busy = false;
}

void AutoTrackRaymarine_pi::SetPluginMessage(wxString& message_id,
                                             wxString& message_body) {
  if (message_id == wxS("AutoTrackRaymarine_pi")) {
    return;  // nothing yet
  } else if (message_id == wxS("AIS")) {
  } else if (message_id == "OCPN_RTE_ACTIVATED") {
    ResetXTE();
    if (m_pilot_state == TRACKING) {
      SetStandby();
    }
    
    m_route_active = true;
    CheckAndUpdateArrivalRadius();
    m_info_dialog->EnableTrackButton(true);
  } else if (message_id == "OCPN_WPT_ARRIVED") {
    m_arrival_radius = m_DTW;  // in meters
    m_arrival = true;
    LOG_VERBOSE(wxT(" OCPN Waypoint Arrived radius=%f"), m_arrival_radius);

  } else if (message_id == "OCPN_RTE_DEACTIVATED" ||
             message_id == "OCPN_RTE_ENDED") {
    m_route_active = false;
    m_XTE = 100000.;  // undefined
    wxCommandEvent event;
    if (m_info_dialog) {
      if (m_pilot_state == TRACKING) {
        m_info_dialog->OnStandby(event);
      }
      m_info_dialog->EnableTrackButton(false);
    }
  }
}

void AutoTrackRaymarine_pi::ResetXTE() {
  m_XTE = 0.;
  m_XTE_P = 0.;
  m_XTE_I = 0.;
  m_XTE_D = 0.;
  m_heading_set = false;
  m_origin_to_dest = -1.;
}

void AutoTrackRaymarine_pi::SetStandby() {
  m_pilot_state = STANDBY;
  if (m_info_dialog) {
    m_info_dialog->EnableHeadingButtons(false);
    m_info_dialog->EnableTrackButton(true);
  }
  // red, for this to function, TextStatus11 should be made public in
  // AutotrackInfoUI.h
  if (m_info_dialog)
    m_info_dialog->TextStatus11->SetBackgroundColour(wxColour(254, 0, 0));
}

void AutoTrackRaymarine_pi::SetAuto() {
  m_pilot_state = AUTO;
  if (m_info_dialog) {
    m_info_dialog->EnableHeadingButtons(true);
  }
  // blue
  if (m_info_dialog)
    m_info_dialog->TextStatus11->SetBackgroundColour(wxColour(0, 128, 255));
}

void AutoTrackRaymarine_pi::SetTracking() {
  if (!m_route_active) {
    LOG_INFO(wxT("Error, trying to start tracking w/o active route"));
    return;
  }
  m_pilot_state = TRACKING;
  if (m_info_dialog) {
    m_info_dialog->EnableHeadingButtons(true);
  }

  ResetXTE();  // reset local XTE calculations
  LOG_VERBOSE(wxString(" zero XTE on O, m_XTE=%f"), m_XTE);
  ZeroXTE();  // zero XTE on OpenCPN
  m_wp_loop_max = 10;
  m_wp_loop = m_wp_loop_max;
  // blue
  if (m_info_dialog)
    m_info_dialog->TextStatus11->SetBackgroundColour(wxColour(0, 255, 64));
}

void AutoTrackRaymarine_pi::Compute() {
  wxCriticalSectionLocker lock(m_exclusive);
  double dist;
  preferences& p = m_prefs;
  double p_factor = m_prefs.p_factor;
  double i_factor = m_prefs.i_factor;
  double d_factor = m_prefs.d_factor;
  double DTW = m_DTW;
  double XTE_for_correction;
  if (isnan(m_BTW)) return;
  if (isnan(m_XTE) || m_XTE == 100000.) return;
  if (m_pilot_state != TRACKING) {
    return;
  }
  if (!m_route_active) return;
  dist = 50.;  // in meters
  double xte = m_XTE;
  if (m_arrival && m_sog > 0.1) {
    m_wp_loop_max = (int)(m_arrival_radius / (m_sog * 1852. / 3600.));
    if (m_wp_loop_max > 36) {
      m_wp_loop_max = 36;
    }
    double heading_change = abs(m_heading_change);
    if (heading_change > 180.) heading_change -= 360.;
    heading_change = abs(heading_change);
    if (heading_change < 10.)
      m_wp_loop_max = 7;
    else if (heading_change < 20.)
      m_wp_loop_max = 15;
    m_wp_loop = m_wp_loop_max;
    LOG_VERBOSE(_(" m_wp_loop_max= %i, m_arrival_radius= %f, m_sog= %f, "
                  "heading_change= %f"),
                m_wp_loop_max, m_arrival_radius, m_sog, heading_change);
  }
  m_arrival = false;
  double factor;
  factor = 1.;
  double differential;

  if (m_wp_loop) {
    // this loop is active during the turn at the waypoint
    factor = ((double)(m_wp_loop_max - m_wp_loop)) / (double)m_wp_loop_max;
    xte =
        xte * 0.5 * (1. + factor);  // temporary lower xte to turn faster at wp
    LOG_VERBOSE(_("  m_max= %i, m_wp_loop= %i, factor=%f, m_XTE=%f, xte=%f"),
                m_wp_loop_max, m_wp_loop, factor, m_XTE, xte);
    m_XTE_D = xte - m_XTE_P;  // difference, but lower at wp
    differential = d_factor * m_XTE_D;
    if (m_wp_loop >= m_wp_loop_max - 1) {
      differential = 0.;
    }
    m_wp_loop--;
  } else {
    m_XTE_D = xte - m_XTE_P;
    if (m_XTE_D > .5) m_XTE_D = .5;
    if (m_XTE_D < -.5)
      m_XTE_D = -.5;  // larger differences caused by arrivals or GPS errors
    differential = d_factor * m_XTE_D;
    // integration of XTE, but prevent too much increase of m_XTE_I when XTE is
    // large don't integrate when in wp loop
    if (xte > -0.25 * dist && xte < 0.25 * dist) {
      m_XTE_I += xte;
    } else if (xte > -0.5 * dist && xte < 0.5 * dist) {
      m_XTE_I += 0.5 * xte;
    } else if (xte > -dist && xte < dist) {
      m_XTE_I += 0.2 * xte;
    }
    // limit max size of m_XTE_I
    if (m_XTE_I > 0.5 * dist / i_factor) {  // in meters
      m_XTE_I = 0.5 * dist / i_factor;
    }
    if (m_XTE_I < -0.5 * dist / i_factor) {  // in meters
      m_XTE_I = -0.5 * dist / i_factor;
    }
  }
  m_XTE_P = xte;  // proportional used as previous xte next time

  XTE_for_correction = p_factor * xte + i_factor * m_XTE_I + differential;
  XTE_for_correction *= m_prefs.sensitivity / 100.;

  LOG_VERBOSE(wxT("XTE_for_cor= %f, xte= %f, i_factor*m_XTE_I= %f, "
                  "d_factor*m_XTE_D= %f, DTW= %f"),
              XTE_for_correction, xte, i_factor * m_XTE_I, differential, DTW);
  if (DTW < 0.) {
    XTE_for_correction = 0.;
  }
  double gamma,
      new_heading;  // angle for correction of heading relative to BTW
  if (dist > 1.) {
    gamma = atan(XTE_for_correction / dist) / (2. * PI) * 360.;
  } else {
    gamma = 0.;
  }
  if (m_origin_to_dest == -1.) {
    m_origin_to_dest = m_BTW;
  }
  double max_angle = m_prefs.max_angle;
  new_heading = m_BTW + gamma;  // bearing of next wp
  LOG_VERBOSE(wxT("gamma= %f, btw= %f, dist=%f, max_angle= %f, "
                  "XTE_for_correction= %f, m_BTW= %f, m_DTW= %f"),
              gamma, m_BTW, dist, max_angle, XTE_for_correction, m_BTW, m_DTW);
  if (gamma > max_angle) {
    LOG_VERBOSE(wxT("AutoTrackRaymarine limited gamma= %f, btw= %f, \
     dist= %f, max_angle= %f, XTE_for_correction= %f"),
                gamma, m_BTW, dist, max_angle, XTE_for_correction);
    new_heading = m_BTW + max_angle;
  } else if (gamma < -max_angle) {
    new_heading = m_BTW - max_angle;
  }
  MOD_ANGLE(new_heading);
  LOG_VERBOSE(_(" new_heading= %f, m_BTW=%f, gamma= %f"), new_heading, m_BTW,
              gamma);
  // don't turn too fast....

  double intermediate_heading;
  double turn = 0.;
  if (!m_heading_set) {  // after reset accept any turn
    new_heading = m_BTW;
    intermediate_heading = new_heading;
    LOG_VERBOSE(wxT(" m_heading_set = true"));
    m_heading_set = true;
  } else {
    intermediate_heading = m_pilot_heading;
    MOD_ANGLE(m_pilot_heading);
    double turnrate = TURNRATE;

    // turn left or right?
    turn = new_heading - m_pilot_heading;
    if (turn > 180.) {
      turn -= 360.;
    }
    if (turn < -180.) {
      turn += 360.;
    }
    if (turn > 80. || turn < -80.) {
      turnrate = 2 * TURNRATE;
    }
    if (turn >= 0.) {  // turn starboard
      if (turn > turnrate) {
        intermediate_heading += turnrate;
      } else {
        intermediate_heading += turn;
      }
    }
    if (turn < 0.) {  // turn port
      if (turn < -turnrate) {
        intermediate_heading -= turnrate;
      } else {
        intermediate_heading += turn;
      }
    }
  }
  MOD_ANGLE(intermediate_heading);
  LOG_VERBOSE(_(" new_heading= %f, m_BTW= %f, intermediate_heading= %f, turn= "
                "%f, m_vessel_heading= %f"),
              new_heading, m_BTW, intermediate_heading, turn, m_vessel_heading);
  double mag_intermediate_heading = intermediate_heading - m_var;
  MOD_ANGLE(mag_intermediate_heading);
  SetPilotHeading(
      mag_intermediate_heading);  // the commands used expect magnetic heading
  m_pilot_heading =
      intermediate_heading;  // This should not be needed, pilot heading
                             // will come from pilot. For testing only.
  if (m_delayed_heading != -1.) {
    SendHSC(m_delayed_heading);  // send heading 1 circle delayed, to improve
                                 // simualation
  }
  m_delayed_heading = intermediate_heading;
}

void AutoTrackRaymarine_pi::ChangePilotHeading(int degrees) {
  if (m_pilot_state == STANDBY || m_pilot_heading == -1. ||
      isnan(m_pilot_heading)) {
    return;
  }
  if (m_pilot_state ==
      TRACKING) {  // N.B.: for the pilot AUTO and TRACKING is the same
    SetAuto();
  }
  double new_mag_pilot_heading = m_pilot_heading + (double)degrees - m_var;
  MOD_ANGLE(new_mag_pilot_heading);
  SetPilotHeading(new_mag_pilot_heading);  // send magnetic heading to Raymarine
  m_pilot_heading +=
      (double)degrees;  // this should not be needed, pilot heading
                        // will come from pilot. For testing only.
  MOD_ANGLE(m_pilot_heading);
  SendHSC(m_pilot_heading);
}

// NMEA0183    NMEA0183;

void AutoTrackRaymarine_pi::SendHSC(double course) {
  // For autopilots that accept this message, I do not know if they exist
  // Used for testing with a modified shipdriver_pi

  /*
  HSC - Heading Steering Command

  1   2 3   4  5
  |   | |   |  |
  $--HSC, x.x, T, x.x, M, *hh<CR><LF>

  Field Number :

  1 Heading Degrees, True

  2. T = True

  3. Heading Degrees, Magnetic

  4. M = Magnetic

  Checksum */

  wxString nmea;
  char sentence[40];
  char checksum = 0;
  char* p;

  snprintf(sentence, sizeof(sentence), "AUHSC,%.1f,T", course);

  for (p = sentence; *p; p++) {
    checksum ^= *p;
  }
  nmea.Printf(wxT("$%s*%02X\r\n"), sentence, (unsigned)checksum);
  PushNMEABuffer(nmea);
}

void AutoTrackRaymarine_pi::SetPilotHeading(double heading) {
  LOG_VERBOSE(wxT("AutoTrackRaymarine_pi SetAutopilotHeading = %f"), heading);

  // commands for NGT-1 in Canboat format
  // std::string standby_command
  //    = "Z,3,126208,7,204,17,01,63,ff,00,f8,04,01,3b,07,03,04,04,00,00,"
  //      "05,ff,ff"; // set standby
  // string auto_command =
  // "Z,3,126208,7,204,17,01,63,ff,00,f8,04,01,3b,07,03,04,04,40,00,05,ff,ff";
  // // set auto
  // std::string msg2 = "
  // Z,3,126208,7,204,14,01,50,ff,00,f8,03,01,3b,07,03,04,06,00,00"; // set 0
  // magnetic
  // string msg3 =
  // "Z,3,126208,7,204,14, 01,50,ff,00,f8,03,01,3b,07,03,04,06,9f,3e";
  // //set 92 magnetic string msg4 =
  // "Z,3,126208,7,204,14,01,50,ff,00,f8,03,01,3b,07,03,04,06,4e,3f";
  // //set 93 example only, magnetic

  std::shared_ptr<std::vector<uint8_t>> payload(
      new std::vector<uint8_t>({0x01, 0x50, 0xff, 0x00, 0xf8, 0x03, 0x01, 0x3b,
                                0x07, 0x03, 0x04, 0x06, 0x00, 0x00}));
  // wxLogMessage(wxT(" payload %0x, %0x, %0x"), payload->at(0), payload->at(1),
  // payload->at(2));

  double heading_normal = heading;
  while (heading_normal < 0) heading_normal += 360;
  while (heading_normal >= 360) heading_normal -= 360;
  uint16_t heading_radials1000 =
      (uint16_t)(heading_normal *
                 174.53);  // heading to be set in thousands of radials
  // wxLogMessage(wxT("AutoTrackRaymarine_pi SetAutopilotHeading2 radials = %i
  // %000x"), heading_radials1000, heading_radials1000);
  uint8_t byte0, byte1;
  byte0 = heading_radials1000 & 0xff;
  byte1 = heading_radials1000 >> 8;
  payload->at(12) = byte0;
  payload->at(13) = byte1;
  // wxLogMessage(wxT("AutoTrackRaymarine_pi SetAutopilotHeading byte0 = %0x,
  // byte1 = %0x"), byte0, byte1);
  int PGN = 126208;
  /*wxLogMessage(wxT("AutoTrackRaymarine_pi SetAutopilotHeading = %f"),
      heading);*/
  WriteCommDriverN2K(m_handleN2k, PGN, 0xcc, 6, payload);
}

void AutoTrackRaymarine_pi::SetPilotAuto() {
  std::shared_ptr<std::vector<uint8_t>> payload(new std::vector<uint8_t>(
      {01, 0x63, 0xff, 0x00, 0xf8, 0x04, 0x01, 0x3b, 0x07, 0x03, 0x04, 0x04,
       0x40, 0x00, 0x05, 0xff, 0xff}));
  //  01, 0x63, 0xff, 0x00, 0xf8, 0x04, 0x01, 0x3b, 0x07, 0x03, 0x04, 0x04,
  //  0x00, 0x00, 0x05, 0xff, 0xff
  int PGN = 126208;
  WriteCommDriverN2K(m_handleN2k, PGN, 0xcc, 3, payload);
}

void AutoTrackRaymarine_pi::SetPilotStandby() {
  // std::string standby_command
  //     = "Z,3,126208,7,204,17,01,63,ff,00,f8,04,01,3b,07,03,04,04,00,00,"
  //       "05,ff,ff"; // set standby
  std::shared_ptr<std::vector<uint8_t>> payload(new std::vector<uint8_t>(
      {01, 0x63, 0xff, 0x00, 0xf8, 0x04, 0x01, 0x3b, 0x07, 0x03, 0x04, 0x04,
       0x00, 0x00, 0x05, 0xff, 0xff}));
  // length = 17
  int PGN = 126208;
  WriteCommDriverN2K(m_handleN2k, PGN, 0xcc, 6, payload);
}

void AutoTrackRaymarine_pi::SetP70Tracking() {  // not tested, not used yet
  std::shared_ptr<std::vector<uint8_t>> payload(
      new std::vector<uint8_t>({0x3b, 0x9f, 0xf0, 0x81, 0x84, 0x46, 0x27, 0x9d,
                                0x4a, 0x00, 0x00, 0x02, 0x08, 0x4e}));
  LOG_VERBOSE(wxT("AutoTrackRaymarine_pi set :Tracking"));
  int PGN = 126208;
  WriteCommDriverN2K(m_handleN2k, PGN, 0xcc, 6, payload);
}
