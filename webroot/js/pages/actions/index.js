import { whichCurrentPage } from '../navbar.js'
import { getStrings } from '../pageLoader.js'
import { exec, toast } from '../../kernelsu.js'

async function _getMonitorState() {
  const stateCmd = await exec('/system/bin/cat /data/adb/rezygisk/state.json')
  if (stateCmd.errno !== 0) {
    toast('Error getting state of ReZygisk!')

    return;
  }

  try {
    const ReZygiskState = JSON.parse(stateCmd.stdout)
    return ReZygiskState.monitor.state
  } catch {
    return null;
  }
}

async function _updateDynamicElement() {
  const monitor_status = document.getElementById('monitor_status')
  const strings = await getStrings('actions')
  const monitorState = await _getMonitorState()

  if (!monitor_status || !strings || monitorState == null) return;

  switch (monitorState) {
    case '0': monitor_status.innerHTML = strings.monitor.status.tracing; break;
    case '1': monitor_status.innerHTML = strings.monitor.status.stopping; break;
    case '2': monitor_status.innerHTML = strings.monitor.status.stopped; break;
    case '3': monitor_status.innerHTML = strings.monitor.status.exiting; break;
    default: monitor_status.innerHTML = strings.monitor.status.unknown;
  }
}

export async function loadOnce() {

}

export async function loadOnceView() {
  return _updateDynamicElement()
}

export async function onceViewAfterUpdate() {
  return _updateDynamicElement()
}

export async function load() {
  const monitor_start = document.getElementById('monitor_start_button')
  const monitor_stop = document.getElementById('monitor_stop_button')
  const monitor_pause = document.getElementById('monitor_pause_button')
  const monitor_status = document.getElementById('monitor_status')
  const strings = await getStrings('actions')
  if (!strings || !monitor_status) return

  const runCtl = (cmd) => exec(`if [ -x /data/adb/modules/rezygisk/bin/zygisk-ptrace64 ]; then /data/adb/modules/rezygisk/bin/zygisk-ptrace64 ctl ${cmd}; else /data/adb/modules/rezygisk/bin/zygisk-ptrace32 ctl ${cmd}; fi`)

  if (monitor_start) {
    monitor_start.onclick = () => {
      if (![ strings.monitor.status.tracing, strings.monitor.status.stopping, strings.monitor.status.stopped ].includes(monitor_status.innerHTML)) return;
      monitor_status.innerHTML = strings.monitor.status.tracing
      runCtl('start')
    }
  }

  if (monitor_stop) {
    monitor_stop.onclick = () => {
      monitor_status.innerHTML = strings.monitor.status.exiting
      runCtl('exit')
    }
  }

  if (monitor_pause) {
    monitor_pause.onclick = () => {
      if (![ strings.monitor.status.tracing, strings.monitor.status.stopping, strings.monitor.status.stopped ].includes(monitor_status.innerHTML)) return;
      monitor_status.innerHTML = strings.monitor.status.stopped
      runCtl('stop')
    }
  }

  return;
}