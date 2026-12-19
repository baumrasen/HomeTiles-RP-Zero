  // Buffer tank tile (types/buffer_tank): charge level (sensor_entity) and
  // 3..4 temperature sensors (flow_entities, top to bottom) with live preview.
  const BUFFER_TANK_TILE_TYPE = 31;
  const BUFFER_TANK_TEMP_FIELDS = Object.freeze([
    'buffer_temp1_entity',
    'buffer_temp2_entity',
    'buffer_temp3_entity',
    'buffer_temp4_entity',
  ]);

  function bufferTankLines(record) {
    return String(record || '').split('\n');
  }

  function bufferTankRecordFromInputs(tab) {
    const lines = BUFFER_TANK_TEMP_FIELDS.map(
      (field) => String(document.getElementById(tab + '_' + field)?.value || '').trim()
    );
    while (lines.length && !lines[lines.length - 1]) lines.pop();
    return lines.join('\n');
  }

  function loadBufferTankFields(tab, data) {
    const levelInput = document.getElementById(tab + '_buffer_level_entity');
    if (levelInput) levelInput.value = String(data?.sensor_entity || '');
    const lines = bufferTankLines(data?.flow_entities || '');
    BUFFER_TANK_TEMP_FIELDS.forEach((field, i) => {
      const input = document.getElementById(tab + '_' + field);
      if (input) input.value = lines[i] || '';
    });
    const fontEl = document.getElementById(tab + '_buffer_tank_value_font');
    if (fontEl) {
      fontEl.value = (data?.sensor_value_font !== undefined && data?.sensor_value_font !== null)
        ? String(data.sensor_value_font) : '0';
      if (typeof syncSwitchChoices === 'function') syncSwitchChoices(tab);
    }
  }

  function saveBufferTankFields(tab, formData) {
    const level = String(document.getElementById(tab + '_buffer_level_entity')?.value || '').trim();
    formData.append('buffer_level_entity', level);
    formData.append('sensor_entity', level);
    formData.append('flow_entities', bufferTankRecordFromInputs(tab));
    formData.append('sensor_value_font', document.getElementById(tab + '_buffer_tank_value_font')?.value || '0');
  }

  function resetBufferTankFields(tab) {
    const levelInput = document.getElementById(tab + '_buffer_level_entity');
    if (levelInput) levelInput.value = '';
    for (const field of BUFFER_TANK_TEMP_FIELDS) {
      const input = document.getElementById(tab + '_' + field);
      if (input) input.value = '';
    }
    const fontEl = document.getElementById(tab + '_buffer_tank_value_font');
    if (fontEl) {
      fontEl.value = '0';
      if (typeof syncSwitchChoices === 'function') syncSwitchChoices(tab);
    }
  }

  function bufferTankTempColor(celsius) {
    if (!Number.isFinite(celsius)) return '#6B7280';
    const stops = [
      [25, [0x3B, 0x9E, 0xFF]],
      [40, [0x4F, 0xD1, 0xC5]],
      [52, [0xF6, 0xAD, 0x55]],
      [62, [0xF9, 0x73, 0x16]],
      [72, [0xFF, 0x5A, 0x36]],
    ];
    if (celsius <= stops[0][0]) return '#3B9EFF';
    if (celsius >= stops[stops.length - 1][0]) return '#FF5A36';
    for (let i = 0; i + 1 < stops.length; i++) {
      if (celsius <= stops[i + 1][0]) {
        const t = (celsius - stops[i][0]) / (stops[i + 1][0] - stops[i][0]);
        const a = stops[i][1];
        const b = stops[i + 1][1];
        const hex = (v) => Math.round(v).toString(16).padStart(2, '0');
        return '#' + hex(a[0] + (b[0] - a[0]) * t) + hex(a[1] + (b[1] - a[1]) * t) + hex(a[2] + (b[2] - a[2]) * t);
      }
    }
    return '#FF5A36';
  }

  function bufferTankStateNumber(entityId, meta) {
    if (!entityId) return NaN;
    const raw = meta?.values ? meta.values[entityId] : null;
    if (raw === null || raw === undefined || raw === '' || raw === 'unknown' || raw === 'unavailable') return NaN;
    const n = Number(String(raw).replace(',', '.'));
    return Number.isFinite(n) ? n : NaN;
  }

  function applyBufferTankPreview(el, tile, meta) {
    if (!el) return;
    el.querySelectorAll(':scope > .tile-icon, :scope > .tile-title, :scope > .tile-value, :scope > .buffer-tank-preview')
      .forEach((node) => node.remove());
    const rootStyle = getComputedStyle(el.isConnected ? el : document.documentElement);
    const scale = parseFloat(rootStyle.getPropertyValue('--radius-preview-scale')) || 0.45;
    const px = (v) => (v * scale).toFixed(1) + 'px';

    const title = String(tile?.title || '').trim() || 'Pufferspeicher';
    const spanW = Number(tile?.span_w) || 1;
    const compact = spanW <= 1.05;
    const levelVal = bufferTankStateNumber(tile?.sensor_entity || '', meta);
    const pct = Number.isFinite(levelVal) ? Math.max(0, Math.min(100, levelVal)) : 0;
    const levelText = Number.isFinite(levelVal) ? Math.round(levelVal) + ' %' : '-- %';

    const tempEntities = bufferTankLines(tile?.flow_entities || '').filter(Boolean).slice(0, 4);
    const count = tempEntities.length || 3;
    const dotSize = px(16);
    const fontMap = { 1: 20, 2: 24, 3: 32, 4: 40, 5: 28 };
    const tempPx = fontMap[Number(tile?.sensor_value_font)] || (compact ? 28 : 32);
    const tempFs = px(tempPx);
    const dotGap = px(10);
    const rows = [];
    const activeColors = [];
    for (let i = 0; i < count; i++) {
      const v = tempEntities[i] ? bufferTankStateNumber(tempEntities[i], meta) : NaN;
      const col = bufferTankTempColor(v);
      if (Number.isFinite(v)) activeColors.push(col);
      const txt = Number.isFinite(v) ? Math.round(v) + ' °C' : '-- °C';
      rows.push(
        '<div style="display:flex;align-items:center;gap:' + dotGap + ';white-space:nowrap;min-width:0;">' +
          '<span style="width:' + dotSize + ';height:' + dotSize + ';border-radius:50%;background:' + col + ';flex:0 0 ' + dotSize + ';"></span>' +
          '<span style="font-size:' + tempFs + ';font-weight:' + (compact ? '500' : '400') + ';line-height:1.15;">' + escapeHtml(txt) + '</span>' +
        '</div>'
      );
    }
    const gradColors = activeColors.length >= 2 ? activeColors : (activeColors.length === 1 ? [activeColors[0], activeColors[0]] : ['#F97316', '#3B9EFF']);
    const grad = 'linear-gradient(to bottom, ' + gradColors.join(', ') + ')';

    const wrap = document.createElement('div');
    wrap.className = 'buffer-tank-preview';
    wrap.style.cssText = 'display:flex;flex-direction:column;width:100%;height:100%;padding:' +
      px(16) + ' ' + px(18) + ';box-sizing:border-box;text-align:left;pointer-events:none;overflow:hidden;';
    wrap.innerHTML =
      '<div style="font-size:' + px(28) + ';font-weight:400;opacity:0.75;line-height:1.2;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;">' + escapeHtml(title) + '</div>' +
      '<div style="font-size:' + px(48) + ';font-weight:400;line-height:1.1;margin-top:' + px(2) + ';margin-bottom:' + px(12) + ';">' + escapeHtml(levelText) + '</div>' +
      '<div style="display:flex;flex:1;gap:' + px(12) + ';min-height:0;align-items:stretch;">' +
        '<div style="position:relative;flex:0 0 34%;background:#34373D;border:' + Math.max(1, Math.round(2 * scale)) + 'px solid #5C6068;border-radius:' + px(18) + ';overflow:hidden;">' +
          '<div style="position:absolute;left:0;right:0;bottom:0;height:' + pct.toFixed(1) + '%;background:' + grad + ';border-radius:' + px(16) + ';"></div>' +
        '</div>' +
        '<div style="display:flex;flex-direction:column;justify-content:space-around;flex:1;min-width:0;">' +
          rows.join('') +
        '</div>' +
      '</div>';
    el.appendChild(wrap);
  }
