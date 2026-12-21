  // Dual-axis 24h sensor graph tile (types/dual_graph): two sensors plotted
  // together with independent Y-axes and colored live value badges.
  const DUAL_GRAPH_TILE_TYPE = 32;

  function loadDualGraphFields(tab, data) {
    const s1 = document.getElementById(tab + '_dual_sensor1_entity');
    if (s1) s1.value = String(data?.sensor_entity || '');
    const s2 = document.getElementById(tab + '_dual_sensor2_entity');
    if (s2) s2.value = String(data?.flow_entities || '').split('\n')[0] || '';
    const u1 = document.getElementById(tab + '_dual_unit1');
    if (u1) u1.value = String(data?.sensor_unit || '');
    const u2 = document.getElementById(tab + '_dual_unit2');
    if (u2) u2.value = String(data?.scene_alias || '');
    const fontEl = document.getElementById(tab + '_dual_value_font');
    if (fontEl) {
      fontEl.value = (data?.sensor_value_font !== undefined && data?.sensor_value_font !== null)
        ? String(data.sensor_value_font) : '0';
      if (typeof syncSwitchChoices === 'function') syncSwitchChoices(tab);
    }
  }

  function saveDualGraphFields(tab, formData) {
    const s1 = String(document.getElementById(tab + '_dual_sensor1_entity')?.value || '').trim();
    const s2 = String(document.getElementById(tab + '_dual_sensor2_entity')?.value || '').trim();
    const u1 = String(document.getElementById(tab + '_dual_unit1')?.value || '').trim();
    const u2 = String(document.getElementById(tab + '_dual_unit2')?.value || '').trim();
    formData.append('dual_sensor1_entity', s1);
    formData.append('sensor_entity', s1);
    formData.append('dual_sensor2_entity', s2);
    formData.append('flow_entities', s2);
    formData.append('dual_unit1', u1);
    formData.append('sensor_unit', u1);
    formData.append('dual_unit2', u2);
    formData.append('sensor_value_font', document.getElementById(tab + '_dual_value_font')?.value || '0');
  }

  function resetDualGraphFields(tab) {
    for (const id of ['_dual_sensor1_entity', '_dual_sensor2_entity', '_dual_unit1', '_dual_unit2']) {
      const el = document.getElementById(tab + id);
      if (el) el.value = '';
    }
    const fontEl = document.getElementById(tab + '_dual_value_font');
    if (fontEl) {
      fontEl.value = '0';
      if (typeof syncSwitchChoices === 'function') syncSwitchChoices(tab);
    }
  }

  function dualGraphFmtVal(entityId, unit, meta) {
    const raw = entityId && meta?.values ? meta.values[entityId] : null;
    if (raw === null || raw === undefined || raw === '' || raw === 'unknown' || raw === 'unavailable') {
      return '--' + (unit ? ' ' + unit : '');
    }
    const n = Number(String(raw).replace(',', '.'));
    const txt = Number.isFinite(n) ? (Math.abs(n) >= 100 ? String(Math.round(n)) : n.toFixed(1).replace('.', ',')) : String(raw);
    return txt + (unit ? ' ' + unit : '');
  }

  function applyDualGraphPreview(el, tile, meta) {
    if (!el) return;
    el.querySelectorAll(':scope > .tile-icon, :scope > .tile-title, :scope > .tile-value, :scope > .dual-graph-preview')
      .forEach((node) => node.remove());
    const rootStyle = getComputedStyle(el.isConnected ? el : document.documentElement);
    const scale = parseFloat(rootStyle.getPropertyValue('--radius-preview-scale')) || 0.45;
    const px = (v) => (v * scale).toFixed(1) + 'px';

    const title = String(tile?.title || '').trim() || 'Dual-Graph';
    const s1 = String(tile?.sensor_entity || '').trim();
    const s2 = String(tile?.flow_entities || '').split('\n')[0]?.trim() || '';
    const u1 = String(tile?.sensor_unit || '').trim() || (s1 && meta?.units?.[s1]) || '';
    const u2 = String(tile?.scene_alias || '').trim() || (s2 && meta?.units?.[s2]) || '';
    const v1 = dualGraphFmtVal(s1, u1, meta);
    const v2 = dualGraphFmtVal(s2, u2, meta);

    const fontMap = { 1: 20, 2: 24, 3: 32, 4: 40, 5: 28 };
    const valFs = px(fontMap[Number(tile?.sensor_value_font)] || 24);
    const dotSz = px(10);

    const wrap = document.createElement('div');
    wrap.className = 'dual-graph-preview';
    wrap.style.cssText = 'display:flex;flex-direction:column;width:100%;height:100%;padding:' +
      px(14) + ' ' + px(16) + ';box-sizing:border-box;text-align:left;pointer-events:none;overflow:hidden;';
    wrap.innerHTML =
      '<div style="font-size:' + px(22) + ';opacity:0.75;line-height:1.15;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;">' + escapeHtml(title) + '</div>' +
      '<div style="display:flex;align-items:center;gap:' + px(14) + ';margin-top:' + px(4) + ';margin-bottom:' + px(8) + ';flex-wrap:nowrap;overflow:hidden;">' +
        '<span style="display:inline-flex;align-items:center;gap:' + px(6) + ';font-size:' + valFs + ';color:#FF8A3D;white-space:nowrap;">' +
          '<span style="width:' + dotSz + ';height:' + dotSz + ';border-radius:50%;background:#FF8A3D;display:inline-block;"></span>' + escapeHtml(v1) +
        '</span>' +
        '<span style="display:inline-flex;align-items:center;gap:' + px(6) + ';font-size:' + valFs + ';color:#38BDF8;white-space:nowrap;">' +
          '<span style="width:' + dotSz + ';height:' + dotSz + ';border-radius:50%;background:#38BDF8;display:inline-block;"></span>' + escapeHtml(v2) +
        '</span>' +
      '</div>' +
      '<div style="flex:1;min-height:0;position:relative;border-radius:' + px(12) + ';background:rgba(255,255,255,0.04);overflow:hidden;">' +
        '<svg viewBox="0 0 200 90" preserveAspectRatio="none" style="width:100%;height:100%;display:block;">' +
          '<line x1="0" y1="22" x2="200" y2="22" stroke="rgba(255,255,255,0.08)" stroke-width="1"/>' +
          '<line x1="0" y1="45" x2="200" y2="45" stroke="rgba(255,255,255,0.08)" stroke-width="1"/>' +
          '<line x1="0" y1="68" x2="200" y2="68" stroke="rgba(255,255,255,0.08)" stroke-width="1"/>' +
          '<path d="M 0 65 Q 35 55, 70 30 T 140 42 T 200 28" fill="none" stroke="#FF8A3D" stroke-width="3" stroke-linecap="round"/>' +
          '<path d="M 0 32 Q 40 42, 80 62 T 150 48 T 200 58" fill="none" stroke="#38BDF8" stroke-width="3" stroke-linecap="round"/>' +
        '</svg>' +
      '</div>';
    el.appendChild(wrap);
  }
