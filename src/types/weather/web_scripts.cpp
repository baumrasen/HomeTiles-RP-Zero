#include "src/types/weather/web_scripts.h"

#include "src/core/config/config_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/fonts/ui_fonts.h"
#include "src/tiles/config/tile_config.h"
#include "src/types/weather/tile_layout.h"
#include "src/types/weather/weather_icons.h"
#include "src/types/weather/widgets.h"

namespace {

// Pixel size of a weather tile font; the 1024x600 forecast unit uses LVGL's
// default font (Montserrat 14).
int weather_font_px(const lv_font_t* font) {
  struct Size {
    const lv_font_t* font;
    int px;
  };
  static const Size kSizes[] = {
#if defined(DEVICE_LAYOUT_480X480)
      {&ui_font_12, 12}, {&ui_font_14, 14},
#endif
      {&ui_font_16, 16}, {&ui_font_20, 20}, {&ui_font_24, 24}, {&ui_font_28, 28},
      {&ui_font_32, 32}, {&ui_font_40, 40}, {&ui_font_48, 48},
  };
  for (const Size& size : kSizes) {
    if (size.font == font) return size.px;
  }
  return font == LV_FONT_DEFAULT ? 14 : 20;
}

// {px, line, base}: a label is as tall as the line height, its baseline
// base_line above the bottom.
// adv/kern: the whole-pixel glyph advances and kerning of a temperature's
// characters as LVGL lays them out (lv_text_get_size), so the preview
// places a unit exactly behind its value (position_tile_value_unit_centered).
void append_weather_font(String& html, const char* key, const lv_font_t* font) {
  char text[96];
  snprintf(text, sizeof(text), "    %s: {px: %d, line: %d, base: %d, adv: {", key,
           weather_font_px(font), static_cast<int>(font->line_height),
           static_cast<int>(font->base_line));
  html += text;
  static constexpr uint32_t kChars[] = {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '.', ',', '-',
                                        0x2212, 0x00B0, 'C', 'F', 'K', ' ', 0x2009};
  for (uint32_t c : kChars) {
    const uint32_t width = lv_font_get_glyph_width(font, c, 0);
    // A glyph the font lacks stays out; the preview then measures the text.
    if (!width) continue;
    snprintf(text, sizeof(text), "'\\u%04X': %u, ", static_cast<unsigned>(c), static_cast<unsigned>(width));
    html += text;
  }
  html += "}, kern: {";
  for (uint32_t a : kChars) {
    const int32_t alone = lv_font_get_glyph_width(font, a, 0);
    if (!alone) continue;
    for (uint32_t b : kChars) {
      const int32_t kern = static_cast<int32_t>(lv_font_get_glyph_width(font, a, b)) - alone;
      if (!kern) continue;
      snprintf(text, sizeof(text), "'\\u%04X\\u%04X': %d, ", static_cast<unsigned>(a),
               static_cast<unsigned>(b), static_cast<int>(kern));
      html += text;
    }
  }
  html += "}},\n";
}

void append_weather_js_string(String& html, const String& value) {
  html += "'";
  for (size_t index = 0; index < value.length(); ++index) {
    const char c = value[index];
    switch (c) {
      case '\\': html += "\\\\"; break;
      case '\'': html += "\\'"; break;
      case '\r': break;
      case '\n': html += "\\n"; break;
      case '<': html += "\\x3c"; break;
      default: html += c; break;
    }
  }
  html += "'";
}

}  // namespace

// The editable JavaScript lives in src/web/assets/admin.js and is served as
// one precompressed, cacheable firmware asset. The weather tile preview takes
// the device's own texts: condition labels, short weekdays and "Today".
void append_weather_scripts(String& html) {
  const char* language = configManager.getConfig().language;
  html += "  <script>\n  const WEATHER_I18N = Object.freeze({\n    conditions: Object.freeze({\n";
  static const char* kConditions[] = {
      "clear-night", "cloudy", "exceptional", "fog", "hail",
      "lightning", "lightning-rainy", "partlycloudy", "pouring",
      "rainy", "snowy", "snowy-rainy", "sunny", "windy",
      "windy-variant"};
  for (const char* condition : kConditions) {
    html += "      '";
    html += condition;
    html += "': ";
    append_weather_js_string(html, i18n::weather_condition_label(language, condition));
    html += ",\n";
  }
  // Sunday first, like weather_weekday_short().
  html += "    }),\n    weekdaysShort: Object.freeze([";
  for (int day = 0; day < 7; ++day) {
    if (day) html += ", ";
    append_weather_js_string(html, i18n::locale(language).weather_weekdays_short[day]);
  }
  html += "]),\n    today: ";
  // The short "today" the tile shows (renderer.cpp, like the popup's).
  append_weather_js_string(html, i18n::weather_today_button_label(language));
  html += "\n  });\n";

  // The tile geometry in display pixels (renderer.cpp, tile_layout.h); the
  // preview scales it like every other tile.
  html += "  const WEATHER_TILE_LAYOUT = Object.freeze({\n";
  char text[160];
  snprintf(text, sizeof(text),
           "    cellW: %d, cellH: %d, gap: %d, padH: %d, padV: %d, colW: %d,\n",
           GRID_CELL_W, GRID_CELL_H, GRID_GAP, static_cast<int>(tile_layout::scale_480(20)),
           static_cast<int>(tile_layout::scale_480(24)), static_cast<int>(WEATHER_FORECAST_COL_W));
  html += text;
  snprintf(text, sizeof(text),
           "    headroom: %d, yOffset: %d, dayTop: %d, iconTop: %d, tempTop: %d, lowTop: %d,\n",
           static_cast<int>(weather_tile::kForecastHeadroom),
           static_cast<int>(weather_tile::kForecastYOffset),
           static_cast<int>(weather_tile::kForecastDayTop),
           static_cast<int>(weather_tile::kForecastIconTop),
           static_cast<int>(weather_tile::kForecastTempTop),
           static_cast<int>(weather_tile::kForecastLowTop));
  html += text;
  snprintf(text, sizeof(text), "    unitDy: %d, valueGap: %d, valueDy: %d, minConditionRoom: %d,\n",
           static_cast<int>(weather_tile::kUnitYOffset), static_cast<int>(weather_tile::kValueGap),
           static_cast<int>(weather_tile::kValueDy), static_cast<int>(tile_layout::scale(60)));
  html += text;
  // What the card's real size shows (widgets.h): the forecast row from this
  // height, the days by their widest text, the condition's narrow rule.
  snprintf(text, sizeof(text), "    forecastMinH: %d, forecastTextW: %d, conditionNarrowW: %d,\n",
           static_cast<int>(WEATHER_FORECAST_MIN_H), static_cast<int>(weather_forecast_text_width(language)),
           static_cast<int>(WEATHER_CONDITION_NARROW_W));
  html += text;
  {
    // The weather icon font copies the MDI line metrics: its em box (the
    // 24-unit grid) starts this far below the label top.
#if defined(DEVICE_LAYOUT_1024X600)
    constexpr int kIconPx = 40;
#elif defined(DEVICE_LAYOUT_480X480)
    constexpr int kIconPx = 32;
#else
    constexpr int kIconPx = 48;
#endif
    const lv_font_t* icon_font = weather_icons::font();
    snprintf(text, sizeof(text), "    iconPx: %d, iconEmDy: %d,\n", kIconPx,
             static_cast<int>(icon_font->line_height - icon_font->base_line) - kIconPx * 21 / 24);
    html += text;
  }
  append_weather_font(html, "value", weather_tile::value_font());
  append_weather_font(html, "day", weather_tile::forecast_day_font());
  append_weather_font(html, "temp", weather_tile::forecast_font());
  append_weather_font(html, "unit", weather_tile::unit_font());
  // A thin space before the unit, a normal space on 1024x600
  // (format_weather_temp_unit in tile_renderer.cpp).
#if defined(DEVICE_LAYOUT_1024X600)
  html += "    unitGap: ' ',\n";
#else
  html += "    unitGap: '\\u2009',\n";
#endif
  html += "  });\n";
#if defined(DEVICE_LINUX_RPZ)
  // On Linux, tall weather tiles (span_h >= 3) render the vertical detail
  // layout (platform/linux/weather_detail_tile.cpp). Emit its CSS and hook
  // applyWeatherPreview + load/saveWeatherFields so the Web Admin preview and
  // editor stay 1:1 with the HDMI display.
  html += R"js(
  document.addEventListener('DOMContentLoaded', function() {
    if (!document.getElementById('weather-detail-linux-style')) {
      const st = document.createElement('style');
      st.id = 'weather-detail-linux-style';
      st.textContent = `
        .weather-detail-linux {
          position: absolute; inset: 0; display: flex; flex-direction: column;
          padding: calc(14px * var(--radius-preview-scale, 0.5)) calc(18px * var(--radius-preview-scale, 0.5));
          gap: calc(4px * var(--radius-preview-scale, 0.5));
          box-sizing: border-box; pointer-events: none; overflow: hidden;
        }
        .weather-detail-linux-hdr {
          display: flex; justify-content: space-between; align-items: center; gap: 6px; flex: 0 0 auto;
        }
        .weather-detail-linux-title {
          font-size: calc(24px * var(--radius-preview-scale, 0.5)); font-weight: 500;
          color: var(--tile-text, #fff); white-space: nowrap; overflow: hidden; text-overflow: ellipsis;
        }
        .weather-detail-linux-now {
          font-size: calc(20px * var(--radius-preview-scale, 0.5));
          color: var(--tile-text-secondary, #a1a1aa); white-space: nowrap;
        }
        .weather-detail-linux-row {
          flex: 1 1 0; min-height: 0; display: flex; flex-direction: column; justify-content: space-between;
          border-top: 1px solid rgba(255, 255, 255, 0.14);
          padding: calc(4px * var(--radius-preview-scale, 0.5)) 0;
        }
        .weather-detail-linux-top, .weather-detail-linux-bot {
          display: flex; justify-content: space-between; align-items: center; gap: 4px;
        }
        .weather-detail-linux-day, .weather-detail-linux-temp {
          font-size: calc(22px * var(--radius-preview-scale, 0.5)); line-height: 1.15;
          color: var(--tile-text, #fff); white-space: nowrap;
        }
        .weather-detail-linux-icons {
          display: flex; justify-content: space-around; align-items: center;
        }
        .weather-detail-linux-ic {
          width: calc(36px * var(--radius-preview-scale, 0.5));
          height: calc(36px * var(--radius-preview-scale, 0.5));
          display: inline-flex; align-items: center; justify-content: center;
          font-size: calc(34px * var(--radius-preview-scale, 0.5)); line-height: 1;
          color: var(--tile-text, #fff);
        }
        .weather-detail-linux-ic svg { width: 100%; height: 100%; display: block; }
        .weather-detail-linux-rain {
          font-size: calc(18px * var(--radius-preview-scale, 0.5)); line-height: 1.15;
          color: #60a5fa; white-space: nowrap;
        }
        .weather-detail-linux-wind {
          font-size: calc(18px * var(--radius-preview-scale, 0.5)); line-height: 1.15;
          color: var(--tile-text-secondary, #a1a1aa); white-space: nowrap;
          border-radius: 4px; padding: 1px 6px;
        }
        .weather-detail-linux-wind.strong {
          background: #facc15; color: #111111; font-weight: 600;
        }
      `;
      document.head.appendChild(st);
    }

    // Wire configurable forecast days (0=Standard, 3..6=Vertical, stored in tile.sensor_decimals).
    function resolveDetailDays(rawDays, spanH) {
      if (spanH < 2) return 0;
      if (rawDays >= 3 && rawDays <= 6) return rawDays;
      if (rawDays === 0) return 0;
      return spanH >= 3 ? 5 : 0;
    }
    if (typeof window.loadWeatherFields === 'function') {
      const origLoad = window.loadWeatherFields;
      window.loadWeatherFields = function(tab, tile) {
        origLoad(tab, tile);
        const sel = document.getElementById(tab + '_weather_forecast_days');
        if (sel) {
          const d = Number(tile?.sensor_decimals);
          const sh = Math.max(1, Number(tile?.span_h) || 1);
          if (d >= 3 && d <= 6) sel.value = String(d);
          else if (d === 0) sel.value = '0';
          else sel.value = sh >= 3 ? '5' : '0';
          if (!sel.dataset.linuxBound) {
            sel.dataset.linuxBound = '1';
            sel.addEventListener('change', function() {
              if (typeof window.updateTilePreview === 'function') window.updateTilePreview(tab);
              if (typeof window.updateDraft === 'function') window.updateDraft(tab);
              if (typeof window.scheduleAutoSave === 'function') window.scheduleAutoSave(tab);
            });
          }
        }
      };
    }
    if (typeof window.saveWeatherFields === 'function') {
      const origSave = window.saveWeatherFields;
      window.saveWeatherFields = function(tab, formData) {
        origSave(tab, formData);
        const sel = document.getElementById(tab + '_weather_forecast_days');
        if (sel && formData && typeof formData.append === 'function') {
          formData.append('weather_forecast_days', sel.value || '0');
        }
      };
    }

    if (typeof window.applyWeatherPreview !== 'function') return;
    const origApplyWeatherPreview = window.applyWeatherPreview;
    const NIGHT_MAP = {
      'weather-sunny': 'weather-night',
      'weather-partly-cloudy': 'weather-night-partly-cloudy'
    };
    const COND_MAP = {
      sunny: 'weather-sunny',
      'clear-night': 'weather-night',
      partlycloudy: 'weather-partly-cloudy',
      cloudy: 'weather-cloudy',
      rainy: 'weather-rainy',
      pouring: 'weather-pouring',
      lightning: 'weather-lightning-rainy',
      'lightning-rainy': 'weather-lightning-rainy',
      snowy: 'weather-snowy',
      'snowy-rainy': 'weather-snowy',
      fog: 'weather-fog',
      windy: 'weather-windy',
      'windy-variant': 'weather-windy',
      hail: 'weather-hail'
    };
    function fmtDayHeading(iso, idx) {
      if (idx === 0) return (typeof WEATHER_TODAY_LABEL === 'string' && WEATHER_TODAY_LABEL) ? WEATHER_TODAY_LABEL : 'Heute';
      if (idx === 1) return 'Morgen';
      if (typeof iso === 'string' && iso.length >= 10 && iso[4] === '-' && iso[7] === '-') {
        return iso.slice(8, 10) + '.' + iso.slice(5, 7) + '.' + iso.slice(0, 4);
      }
      return '--';
    }
    function renderDetailIcon(name, colored) {
      if (!name) return '';
      if (colored && typeof WEATHER_ICONS === 'object' && WEATHER_ICONS[name] && typeof weatherIconSvg === 'function') {
        return '<span class="weather-detail-linux-ic">' + weatherIconSvg(name, false) + '</span>';
      }
      return '<span class="weather-detail-linux-ic"><i class="mdi mdi-' + escapeHtml(name) + '"></i></span>';
    }
    window.applyWeatherPreview = function(el, state, tile, iconName, forcedColor) {
      const spanH = Math.max(1, Number(tile?.span_h) || 1);
      const existing = el ? el.querySelector(':scope > .weather-detail-linux') : null;
      let tabPrefix = '';
      if (el) {
        if (el.id && el.id.indexOf('_tile_') > 0) tabPrefix = el.id.split('_tile_')[0];
        else tabPrefix = el.closest('[data-tab]')?.dataset?.tab || '';
      }
      let rawDays = (tile && tile.sensor_decimals !== undefined) ? Number(tile.sensor_decimals) : 0xFF;
      if (el && el.classList.contains('active') && tabPrefix) {
        const sel = document.getElementById(tabPrefix + '_weather_forecast_days');
        if (sel && sel.value !== '') rawDays = Number(sel.value);
      }
      const dayCount = resolveDetailDays(rawDays, spanH);
      if (!el || dayCount < 3) {
        if (existing) existing.remove();
        if (el) {
          el.querySelectorAll(':scope > .tile-icon, :scope > .tile-icon-disc, :scope > .tile-title')
            .forEach(n => { n.style.display = ''; });
        }
        return origApplyWeatherPreview(el, state, tile, iconName, forcedColor);
      }
      el.querySelectorAll(':scope > .weather-preview-row, :scope > .weather-preview-day, ' +
        ':scope > .weather-preview-icon, :scope > .weather-preview-temp-value, ' +
        ':scope > .weather-preview-temp-unit, :scope > .weather-detail-linux').forEach(n => n.remove());
      const titleNode = el.querySelector(':scope > .tile-title');
      const liveTitleInput = (el.classList.contains('active') && tabPrefix)
        ? document.getElementById(tabPrefix + '_tile_title') : null;
      const title = (tile?.title && String(tile.title).trim()) ||
        (liveTitleInput?.value && String(liveTitleInput.value).trim()) ||
        (titleNode?.textContent && titleNode.textContent.trim()) || 'Wetter';
      el.querySelectorAll(':scope > .tile-icon, :scope > .tile-icon-disc, :scope > .tile-title')
        .forEach(n => { n.style.display = 'none'; });

      const colored = Number(tile?.sensor_display_mode) !== 1;
      const condLabel = state && state.condition && typeof weatherConditionLabel === 'function'
        ? weatherConditionLabel(state.condition) : '';
      const hasTemp = state && state.temperature !== null && state.temperature !== undefined && !Number.isNaN(Number(state.temperature));
      const nowParts = [];
      if (condLabel && condLabel !== '--') nowParts.push(condLabel);
      if (hasTemp) nowParts.push(Number(state.temperature).toFixed(1) + (state.unit || '°C'));
      const nowText = nowParts.length ? nowParts.join(' · ') : '--';

      const fc = Array.isArray(state?.forecast) ? state.forecast.slice(0, dayCount) : [];
      let rowsHtml = '';
      for (let d = 0; d < dayCount; ++d) {
        const entry = fc[d] || null;
        const dt = entry ? String(entry.date_local || entry.datetime || '') : '';
        const heading = fmtDayHeading(dt, d);
        const hi = entry && entry.temperature != null ? Math.round(Number(entry.temperature)) : null;
        const loRaw = entry ? (entry.templow ?? entry.temperature_low ?? entry.temp_low ?? entry.low) : null;
        const lo = loRaw != null ? Math.round(Number(loRaw)) : null;
        const tempStr = hi !== null && lo !== null ? ('T: ' + hi + '/' + lo + '°C')
          : (hi !== null ? ('T: ' + hi + '°C') : 'T: --');

        let dayIcon = entry && entry.icon ? String(entry.icon).replace(/^mdi:/, '') : '';
        if (!dayIcon && entry && entry.condition) {
          dayIcon = COND_MAP[String(entry.condition).toLowerCase()] || 'weather-cloudy';
        }
        if (!dayIcon) dayIcon = 'weather-cloudy';
        let iconsHtml = '';
        for (let q = 0; q < 4; ++q) {
          const qIcon = (q === 3 && NIGHT_MAP[dayIcon]) ? NIGHT_MAP[dayIcon] : dayIcon;
          iconsHtml += renderDetailIcon(qIcon, colored);
        }

        const prob = entry && entry.precipitation_probability != null ? Math.round(Number(entry.precipitation_probability)) : null;
        const mm = entry && entry.precipitation != null ? Number(entry.precipitation).toFixed(1) : null;
        const rainStr = (prob !== null && mm !== null) ? (prob + '% / ' + mm + ' mm')
          : (mm !== null ? (mm + ' mm') : (prob !== null ? (prob + '%') : ''));

        const windVal = entry && entry.wind_speed != null ? Math.round(Number(entry.wind_speed)) : null;
        const bearing = entry && entry.wind_bearing ? String(entry.wind_bearing) : '';
        const strong = windVal !== null && windVal >= 35;
        const windStr = strong ? ('starker Wind ' + bearing).trim()
          : (windVal !== null ? ((bearing ? bearing + ' ' : '') + windVal + ' km/h') : '');

        rowsHtml += '<div class="weather-detail-linux-row">' +
          '<div class="weather-detail-linux-top">' +
            '<span class="weather-detail-linux-day">' + escapeHtml(heading) + '</span>' +
            '<span class="weather-detail-linux-temp">' + escapeHtml(tempStr) + '</span>' +
          '</div>' +
          '<div class="weather-detail-linux-icons">' + iconsHtml + '</div>' +
          '<div class="weather-detail-linux-bot">' +
            '<span class="weather-detail-linux-rain">' + escapeHtml(rainStr) + '</span>' +
            '<span class="weather-detail-linux-wind' + (strong ? ' strong' : '') + '">' + escapeHtml(windStr) + '</span>' +
          '</div>' +
        '</div>';
      }

      const detailHtml = '<div class="weather-detail-linux">' +
        '<div class="weather-detail-linux-hdr">' +
          '<span class="weather-detail-linux-title">' + escapeHtml(title) + '</span>' +
          '<span class="weather-detail-linux-now">' + escapeHtml(nowText) + '</span>' +
        '</div>' +
        rowsHtml +
      '</div>';
      const handles = el.querySelector(':scope > .tile-resize-handle');
      if (handles) handles.insertAdjacentHTML('beforebegin', detailHtml);
      else el.insertAdjacentHTML('beforeend', detailHtml);
    };
  });
  )js";
#endif
  html += "  </script>\n";
}
