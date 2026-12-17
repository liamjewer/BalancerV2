const T_SCALE = 1;
let windowSec = 10;
let zoomed = false;

const slider = document.getElementById('windowSlider');
slider.addEventListener('input', () => {
  windowSec = Number(slider.value);
  document.getElementById('windowLabel').textContent = windowSec;
});

document.getElementById('resetZoom').addEventListener('click', () => {
  chart.resetZoom();
  zoomed = false;
});

let selected = [];
let paused = false;

const chart = new Chart(document.getElementById('dataChart'), {
  type: 'line',
  data: { datasets: [] },
  options: {
    animation: false,
    parsing: false,
    scales: { x: { type: 'linear' }, y: { beginAtZero: true } },
    maintainAspectRatio: false,
    plugins: {
      zoom: {
        zoom: {
          wheel: { enabled: true },
          pinch: { enabled: true },
          mode: 'x',
          onZoomComplete: () => { zoomed = true; }
        },
        pan: {
          enabled: true,
          mode: 'x',
          onPanComplete: () => { zoomed = true; }
        }
      }
    }
  }
});

function updateGraph() {
  const win = windowSec * T_SCALE;
  const latest = samples.length ? samples[samples.length - 1].t : 0;

  // drop samples older than the window
  const firstKeep = samples.findIndex(s => s.t >= latest - win);
  if (firstKeep > 0) samples.splice(0, firstKeep);

  chart.data.datasets = selected.map(name => ({
    label: name,
    data: samples.map(s => ({ x: s.t, y: s[name] })),
    borderWidth: 1,
    pointRadius: 0,
    stepped: true
  }));

  if (!zoomed) {
    chart.options.scales.x.min = latest - win;
    chart.options.scales.x.max = latest;
  }
  chart.update('none');
}

document.getElementById('selections').addEventListener('change', refreshSelection);
refreshSelection();

function refreshSelection() {
  selected = [...document.querySelectorAll('#selections input:checked')]
    .map(box => box.value);
  samples.length = 0;
}

pauseButton = document.getElementById('pause');
pauseButton.addEventListener('click', pauseGraph);

function pauseGraph() {
  if(paused){
    pauseButton.innerHTML = '<i data-lucide="pause"></i>';
    paused = false;
  }else{
    pauseButton.innerHTML = '<i data-lucide="play"></i>';
    paused = true;
  }

  lucide.createIcons();
}

function exportCsv() {
  if (!samples.length) return;

  const cols = ['t', ...selected];
  const rows = samples.map(s => cols.map(c => s[c] ?? '').join(','));
  const csv = [cols.join(','), ...rows].join('\n');

  const url = URL.createObjectURL(new Blob([csv], { type: 'text/csv' }));
  const a = document.createElement('a');
  a.href = url;
  a.download = 'bv2_' + new Date().toISOString().replace(/[:.]/g, '-') + '.csv';
  a.click();
  URL.revokeObjectURL(url);
}

document.getElementById('exportCsv').addEventListener('click', exportCsv);