  // HA-style stacked hourly energy bar chart tile (types/energy_chart):
  // grid import (blue) + solar self-consumption (amber) stacked above 0,
  // grid export (purple) below 0.
  const ENERGY_CHART_TILE_TYPE = 33;
  const ENERGY_CHART_FIELDS = Object.freeze([
    'energy_chart_grid_in',
    'energy_chart_grid_out',
    'energy_chart_pv',
  ]);

  function energyChartRecordFromInputs(tab) {
    const lines = ENERGY_CHART_FIELDS.map(
      (field) => String(document.getElementById(tab + '_' + field)?.value || '').trim()
    );
    while (lines.length && !lines[lines.length - 1]) lines.pop();
    return lines.join('\n');
  }

  function loadEnergyChartFields(tab, data) {
    const lines = String(data?.flow_entities || '').split('\n');
    ENERGY_CHART_FIELDS.forEach((field, i) => {
      const input = document.getElementById(tab + '_' + field);
      if (input) input.value = lines[i] || '';
    });
  }

  function saveEnergyChartFields(tab, formData) {
    ENERGY_CHART_FIELDS.forEach((field) => {
      formData.append(field, String(document.getElementById(tab + '_' + field)?.value || '').trim());
    });
    formData.append('flow_entities', energyChartRecordFromInputs(tab));
  }

  function resetEnergyChartFields(tab) {
    for (const field of ENERGY_CHART_FIELDS) {
      const input = document.getElementById(tab + '_' + field);
      if (input) input.value = '';
    }
  }

  function applyEnergyChartPreview(el, tile) {
    if (!el) return;
    el.querySelectorAll(':scope > .tile-icon, :scope > .tile-title, :scope > .tile-value, :scope > .energy-chart-preview')
      .forEach((node) => node.remove());
    const rootStyle = getComputedStyle(el.isConnected ? el : document.documentElement);
    const scale = parseFloat(rootStyle.getPropertyValue('--radius-preview-scale')) || 0.45;
    const px = (v) => (v * scale).toFixed(1) + 'px';

    const title = String(tile?.title || '').trim() || 'Strom';
    // Sample hourly profile matching HA Energy chart look
    const bars = [
      [0.35, 0, 0], [0.42, 0, 0], [0.36, 0, 0], [0.35, 0, 0],
      [0.38, 0, 0], [0.55, 0, 0], [0.70, 0, 0], [0.85, 0, 0],
      [0.90, 0.05, 0.04], [2.45, 0.30, 0.22], [1.55, 0.32, 0.25], [0.80, 0.45, 0.35]
    ];
    const zeroY = 76;
    const scaleY = 22;
    let svgBars = '';
    for (let i = 0; i < bars.length; i++) {
      const [gridIn, pvSelf, gridOut] = bars[i];
      const x = 18 + i * 9.5;
      const w = 6.8;
      const pvH = pvSelf * scaleY;
      const gH = gridIn * scaleY;
      const expH = gridOut * scaleY;
      if (pvH > 0.5) {
        svgBars += `<rect x="${x}" y="${(zeroY - pvH).toFixed(1)}" width="${w}" height="${pvH.toFixed(1)}" rx="1.5" fill="rgba(217,119,6,0.75)" stroke="#F59E0B" stroke-width="0.9"/>`;
      }
      if (gH > 0.5) {
        svgBars += `<rect x="${x}" y="${(zeroY - pvH - gH).toFixed(1)}" width="${w}" height="${gH.toFixed(1)}" rx="2" fill="rgba(43,108,176,0.70)" stroke="#63B3ED" stroke-width="0.9"/>`;
      }
      if (expH > 0.5) {
        svgBars += `<rect x="${x}" y="${zeroY}" width="${w}" height="${expH.toFixed(1)}" rx="2" fill="rgba(107,70,193,0.70)" stroke="#B794F4" stroke-width="0.9"/>`;
      }
    }

    const wrap = document.createElement('div');
    wrap.className = 'energy-chart-preview';
    wrap.style.cssText = 'display:flex;flex-direction:column;width:100%;height:100%;padding:' +
      px(14) + ' ' + px(16) + ';box-sizing:border-box;text-align:left;pointer-events:none;overflow:hidden;';
    wrap.innerHTML =
      '<div style="display:flex;justify-content:space-between;align-items:baseline;margin-bottom:' + px(4) + ';">' +
        '<span style="font-size:' + px(24) + ';opacity:0.9;">' + escapeHtml(title) + '</span>' +
        '<span style="font-size:' + px(16) + ';opacity:0.65;">kWh</span>' +
      '</div>' +
      '<div style="flex:1;min-height:0;position:relative;">' +
        '<svg viewBox="0 0 250 100" preserveAspectRatio="none" style="width:100%;height:100%;display:block;">' +
          '<line x1="16" y1="20" x2="246" y2="20" stroke="rgba(255,255,255,0.08)" stroke-width="0.8"/>' +
          '<line x1="16" y1="48" x2="246" y2="48" stroke="rgba(255,255,255,0.08)" stroke-width="0.8"/>' +
          '<line x1="16" y1="76" x2="246" y2="76" stroke="rgba(255,255,255,0.28)" stroke-width="1"/>' +
          svgBars +
        '</svg>' +
      '</div>' +
      '<div style="display:flex;gap:' + px(12) + ';font-size:' + px(14) + ';opacity:0.8;margin-top:' + px(4) + ';justify-content:center;">' +
        '<span><span style="color:#63B3ED;">●</span> Netz</span>' +
        '<span><span style="color:#F59E0B;">●</span> PV</span>' +
        '<span><span style="color:#B794F4;">●</span> Einspeis.</span>' +
      '</div>';
    el.appendChild(wrap);
  }
