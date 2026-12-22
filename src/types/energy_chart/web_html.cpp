#include "src/types/energy_chart/web_html.h"

#include "src/core/config/config_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/web/server/web_admin_utils.h"

void append_energy_chart_fields_html(String& html, const String& tab_id) {
  using i18n::EnergyChartLabel;
  const char* language = configManager.getConfig().language;
  html += R"html(
            <!-- Energy Chart Fields -->
            <div id=")html";
  html += tab_id;
  html += R"html(_energy_chart_fields" class="type-fields" data-auto-title=")html";
  appendHtmlEscaped(html, i18n::energy_chart_label(language, EnergyChartLabel::Type));
  html += R"html(" data-auto-icon="chart-bar">
              <div class="tile-place" data-tile-place="top">
)html";

  const struct {
    const char* field;
    EnergyChartLabel label;
  } fields[] = {
      {"energy_chart_grid_in", EnergyChartLabel::GridIn},
      {"energy_chart_grid_out", EnergyChartLabel::GridOut},
      {"energy_chart_pv", EnergyChartLabel::Pv},
  };
  for (const auto& f : fields) {
    html += "                ";
    appendEntityPickerField(html, tab_id, f.field, i18n::energy_chart_label(language, f.label), "sensors");
    html += "\n";
  }

  html += "              </div>\n            </div>\n";
}
