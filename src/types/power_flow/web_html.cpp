#include "src/types/power_flow/web_html.h"

#include "src/core/config/config_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/types/switch/web_html.h"
#include "src/web/server/render/value_size_attrs.h"
#include "src/web/server/web_admin_utils.h"

namespace {

void append_checkbox(String& html, const String& tab_id, const char* field, const char* label, bool checked) {
  html += R"html(                <label class="inline-checkbox"><input type="checkbox" id=")html";
  html += tab_id;
  html += "_";
  html += field;
  html += checked ? "\" checked> " : "\"> ";
  appendHtmlEscaped(html, label);
  html += "</label>\n";
}

// A group the editor shows elsewhere (data-tile-place; type-selection.js
// placeTileTypeParts): under Title and Icon, at the top of the settings or
// in the Color group.
void open_place(String& html, const char* place) {
  html += R"html(              <div class="tile-place" data-tile-place=")html";
  html += place;
  html += "\">\n";
}

void close_place(String& html) { html += "              </div>\n"; }

}  // namespace

// The node sensors in Home Assistant's order (solar, grid, battery, its
// charge, home) at the top of the settings, each sign option right under its
// sensor; "Show title and icon" under Title and Icon, the card in Color (user
// 2026-10-26). Every field is an entity picker of the sensor list; an empty
// node is left out of the flow. Without an entity of its own the tile's Auto
// title is the type's name and its icon the header's lightning bolt.
void append_power_flow_fields_html(String& html, const String& tab_id) {
  using i18n::PowerFlowLabel;
  const char* language = configManager.getConfig().language;
  const auto& tr = i18n::strings(language);
  html += R"html(
            <!-- Power Flow Fields -->
            <div id=")html";
  html += tab_id;
  html += R"html(_power_flow_fields" class="type-fields" data-auto-title=")html";
  appendHtmlEscaped(html, i18n::power_flow_label(language, PowerFlowLabel::Type));
  html += R"html(" data-auto-icon="lightning-bolt">
)html";
  open_place(html, "head");
  append_checkbox(html, tab_id, "flow_header", i18n::power_flow_label(language, PowerFlowLabel::ShowHeader), false);
  close_place(html);
  open_place(html, "top");
  append_checkbox(html, tab_id, "flow_extended", i18n::power_flow_label(language, PowerFlowLabel::ExtendedStyle), false);
  const struct {
    const char* field;
    PowerFlowLabel label;
    const char* invert;
    bool extended_only;
  } nodes[] = {{"flow_pv_entity", PowerFlowLabel::SolarPower, nullptr, false},
               {"flow_pv_secondary_entity", PowerFlowLabel::SolarSecondaryPower, nullptr, true},
               {"flow_grid_entity", PowerFlowLabel::GridPower, "flow_grid_invert", false},
               {"flow_grid_export_entity", PowerFlowLabel::GridExportPower, nullptr, true},
               {"flow_battery_entity", PowerFlowLabel::BatteryPower, "flow_battery_invert", false},
               {"flow_battery_charge_entity", PowerFlowLabel::BatteryCharge, nullptr, false},
               {"flow_home_entity", PowerFlowLabel::HomePower, nullptr, false},
               {"flow_daily_pv_entity", PowerFlowLabel::DailyPv, nullptr, true},
               {"flow_daily_export_entity", PowerFlowLabel::DailyExport, nullptr, true},
               {"flow_daily_import_entity", PowerFlowLabel::DailyImport, nullptr, true},
               {"flow_daily_home_entity", PowerFlowLabel::DailyHome, nullptr, true}};
  for (const auto& node : nodes) {
    if (node.extended_only) html += "                <div class=\"flow-extended-only\">\n";
    html += "                ";
    appendEntityPickerField(html, tab_id, node.field, i18n::power_flow_label(language, node.label), "sensors");
    html += "\n";
    if (node.invert) {
      append_checkbox(html, tab_id, node.invert, i18n::power_flow_label(language, PowerFlowLabel::InvertSign), false);
    }
    if (node.extended_only) html += "                </div>\n";
  }
  close_place(html);
  open_place(html, "color");
  append_checkbox(html, tab_id, "flow_card", i18n::power_flow_label(language, PowerFlowLabel::ShowCard), true);
  close_place(html);
  const SwitchChoice sizes[] = {{"0", tr.sensor_value_size_default}, {"1", "20"}, {"2", "24"},
                                {"5", "28"}, {"3", "32"}, {"4", "40"}};
  String size_attrs;
  append_value_size_attrs(size_attrs, tile_layout::content_font_20(), tr.sensor_value_size_default);
  append_switch_choice(html, tab_id, "flow_value_font", tr.sensor_value_size, sizes, 6, size_attrs);
  html += R"html(            </div>
)html";
}
