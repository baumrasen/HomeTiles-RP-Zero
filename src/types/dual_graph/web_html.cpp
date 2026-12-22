#include "src/types/dual_graph/web_html.h"

#include "src/core/config/config_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/types/switch/web_html.h"
#include "src/web/server/render/value_size_attrs.h"
#include "src/web/server/web_admin_utils.h"

void append_dual_graph_fields_html(String& html, const String& tab_id) {
  using i18n::DualGraphLabel;
  const char* language = configManager.getConfig().language;
  const auto& tr = i18n::strings(language);
  html += R"html(
            <!-- Dual Graph Fields -->
            <div id=")html";
  html += tab_id;
  html += R"html(_dual_graph_fields" class="type-fields" data-auto-title=")html";
  appendHtmlEscaped(html, i18n::dual_graph_label(language, DualGraphLabel::Type));
  html += R"html(" data-auto-icon="chart-line">
              <div class="tile-place" data-tile-place="top">
                )html";
  appendEntityPickerField(html, tab_id, "dual_sensor1_entity",
                          i18n::dual_graph_label(language, DualGraphLabel::Sensor1), "sensors");
  html += "\n                <label>";
  appendHtmlEscaped(html, i18n::dual_graph_label(language, DualGraphLabel::Unit1));
  html += "</label>\n                <input type=\"text\" id=\"";
  html += tab_id;
  html += "_dual_unit1\" placeholder=\"°C\">\n                ";
  appendEntityPickerField(html, tab_id, "dual_sensor2_entity",
                          i18n::dual_graph_label(language, DualGraphLabel::Sensor2), "sensors");
  html += "\n                <label>";
  appendHtmlEscaped(html, i18n::dual_graph_label(language, DualGraphLabel::Unit2));
  html += "</label>\n                <input type=\"text\" id=\"";
  html += tab_id;
  html += "_dual_unit2\" placeholder=\"%\">\n              </div>\n";

  const SwitchChoice sizes[] = {{"0", tr.sensor_value_size_default}, {"1", "20"}, {"2", "24"},
                                {"5", "28"}, {"3", "32"}, {"4", "40"}};
  String size_attrs;
  append_value_size_attrs(size_attrs, &ui_font_24, tr.sensor_value_size_default);
  append_switch_choice(html, tab_id, "dual_value_font", tr.sensor_value_size, sizes, 6, size_attrs);
  html += "            </div>\n";
}
