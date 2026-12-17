const PORT = 3683;

const ws = new WebSocket(`ws://${location.hostname}:${PORT}`);

const stateReadout = document.getElementById("stateReadout");

const clamp = (val, min, max) => Math.min(Math.max(val, min), max);
const inRange = (val, min, max) => val >= min && val <= max;

clientConsole = document.getElementById("console");
connectionIndicator = document.getElementById("connection");

tiltStage = document.getElementById("tiltStage");
pitchReadout = document.getElementById("pitchReadout");
lSpeedReadout = document.getElementById("lSpeedReadout");
rSpeedReadout = document.getElementById("rSpeedReadout");
uptimeReadout = document.getElementById("uptime");
runtimeReadout = document.getElementById("runtime");

battery = document.getElementById("battery");

const samples = [];
var graphWindow = 3500; // 60 s at 50 Hz max graph window, trimmed in updateGraph()

robotPingTime = 0.0;
robotPongTime = 0.0;
robotLatency = 0.0;


ws.onopen = () => {
  console.log("connected to " + PORT);

  send("disable", "true")
  displayConnected();
};

ws.onmessage = (event) => {
  const msg = JSON.parse(event.data);

  switch (msg.type) {
    case "state":
      stateReadout.textContent = msg.value;
      break;
    case "console":
      clientConsole.insertAdjacentText("beforeend", "B-V2: " + msg.value + "\n");
      // keeps the most current message on the bottom
      clientConsole.scrollTop = clientConsole.scrollHeight;
      break;
    case "pyPong":
      robotPongTime = performance.now();
      robotLatency = robotPongTime - robotPingTime;
      const hmiLat = document.getElementById("hmiLat");
      hmiLat.style = "--p: " + clamp(1.0-(robotLatency/100), 0, 1) + ";";
      const hmiGaugeParts = hmiLat.querySelectorAll(".needle, .hub");

      if(inRange(1.0-(robotLatency/100), 0, 1)){
        hmiGaugeParts.forEach(el => el.style.backgroundColor = "");
      }else{
        hmiGaugeParts.forEach(el => el.style.backgroundColor = "red");
      }

      hmiLat.querySelector('.reading').textContent = robotLatency.toFixed(2) + " ms";

      break;
    case "ctrl_hz":
      controlFrequency = document.getElementById("controlFreq");
      controlFrequency.style = "--p: " + clamp(msg.value/200, 0, 1) + ";";
      controlFrequency.querySelector('.reading').textContent = msg.value.toFixed(2) + " Hz";
      
      const cfGaugeParts = controlFrequency.querySelectorAll(".needle, .hub");

      if(inRange(msg.value/200, 0, 1)){
        cfGaugeParts.forEach(el => el.style.backgroundColor = "");
      }else{
        cfGaugeParts.forEach(el => el.style.backgroundColor = "red");
      }

      break;
    case "robo_hz":
      const robotFrequency = document.getElementById("robotFreq");
      robotFrequency.style = "--p: " + clamp(msg.value/100, 0, 1) + ";";
      robotFrequency.querySelector('.reading').textContent = msg.value.toFixed(2) + " Hz";
      
      const rfGaugeParts = robotFrequency.querySelectorAll(".needle, .hub");

      if(inRange(msg.value/100, 0, 1)){
        rfGaugeParts.forEach(el => el.style.backgroundColor = "");
      }else{
        rfGaugeParts.forEach(el => el.style.backgroundColor = "red");
      }

      break;
    case "cpp_lat":
      const pipeLat = document.getElementById("pipeLat");
      pipeLat.style = "--p: " + clamp(1.0-(msg.value/1000), 0, 1) + ";";
      pipeLat.querySelector('.reading').textContent = msg.value.toFixed(2) + " μs";
      
      const cppGaugeParts = pipeLat.querySelectorAll(".needle, .hub");

      if(inRange(1.0-(msg.value/1000), 0, 1)){
        cppGaugeParts.forEach(el => el.style.backgroundColor = "");
      }else{
        cppGaugeParts.forEach(el => el.style.backgroundColor = "red");
      }

      break;
    case "telemetry": {
      const { t, tilt, rspeed, lspeed } = msg.value;

      //graphing
      if(!paused){
        const s = { t: msg.value.t };
        for (const name of selected)
          s[name] = msg.value[name];

        samples.push(s);
        if (samples.length > graphWindow)
          samples.shift();

        updateGraph();
      }

      //readouts/visualizations
      tiltStage.style = "--tilt: " + tilt * -1 + "deg;";
      pitchReadout.textContent = tilt.toFixed(2);
      rSpeedReadout.textContent = (rspeed * 100).toFixed(2); // m/s to cm/s
      lSpeedReadout.textContent = (lspeed * 100).toFixed(2); // m/s to cm/s
      runtimeReadout.textContent = t.toFixed(2);
      
      break;
    }
    case "uptime":
      uptimeReadout.textContent = msg.value.toFixed(2);
      
      break;
    case "battery":
      const rawPercent = ((msg.value - 11.4) / (12.6 - 11.4)) * 100;
      const percent = Math.min(100, Math.max(0, rawPercent));

      battery.textContent = msg.value.toFixed(2) + " V";
      battery.style.backgroundImage = `linear-gradient(90deg, var(--blue) ${percent}%, var(--bg) ${percent}%)`;
      
      break;
    default:
      console.log("received:", msg);

      break;
  }
};

ws.onclose = (e) => {
  console.log("disconnected", e.code);

  if (e.code === 1013) {
    displayBusy();
    return;
  }

  displayDisconnected();
};

ws.onerror = (err) => {
  console.log("error", err);
  
  displayDisconnected();
};
  

function send(type, value) {
  if (ws.readyState !== WebSocket.OPEN) return;
  ws.send(JSON.stringify({ type: type, value: value }));
}

function displayConnected(){
  connectionIndicator.classList.add("connected");
  connectionIndicator.classList.remove("busy");
  connectionIndicator.getElementsByTagName("svg")[0].setAttribute('data-lucide', 'globe');

  lucide.createIcons(); //re-render
}

function displayBusy(){
  connectionIndicator.classList.remove("connected");
  connectionIndicator.classList.add("busy"); 
  connectionIndicator.getElementsByTagName("svg")[0].setAttribute('data-lucide', 'hourglass');

  lucide.createIcons(); //re-render
}

function displayDisconnected(){
  connectionIndicator.classList.remove("connected");
  connectionIndicator.classList.remove("busy");
  connectionIndicator.getElementsByTagName("svg")[0].setAttribute('data-lucide', 'globe-off');

  lucide.createIcons(); //re-render
}