#include "src/types/buffer_tank/web_html.h"

#include "src/core/config/config_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/web/server/web_admin_utils.h"

void append_buffer_tank_fields_html(String& html, const String& tab_id) {
  using i18n::BufferTankLabel;
  const char* language = configManager.getConfig().language;
  html += R"html(
            <!-- Buffer Tank Fields -->
            <div id=")html";
  html += tab_id;
  html += R"html(_buffer_tank_fields" class="type-fields" data-auto-title=")html";
  appendHtmlEscaped(html, i18n::buffer_tank_label(language, BufferTankLabel::Type));
  html += R"html(" data-auto-icon="water-boiler">
              <div class="tile-place" data-tile-place="top">
)html";

  const struct {
    const char* field;
    BufferTankLabel label;
  } fields[] = {
      {"buffer_level_entity", BufferTankLabel::Level},
      {"buffer_temp1_entity", BufferTankLabel::Temp1},
      {"buffer_temp2_entity", BufferTankLabel::Temp2},
      {"buffer_temp3_entity", BufferTankLabel::Temp3},
      {"buffer_temp4_entity", BufferTankLabel::Temp4},
  };
  for (const auto& f : fields) {
    html += "                ";
    appendEntityPickerField(html, tab_id, f.field, i18n::buffer_tank_label(language, f.label), "sensors");
    html += "\n";
  }

  html += R"html(              </div>
            </div>
)html";
}
