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
    case '0': monitor_status.textContent = strings.monitor.status.tracing; break;
    case '1': monitor_status.textContent = strings.monitor.status.stopping; break;
    case '2': monitor_status.textContent = strings.monitor.status.stopped; break;
    case '3': monitor_status.textContent = strings.monitor.status.exiting; break;
    default: monitor_status.textContent = strings.monitor.status.unknown;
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

  await _updateDynamicElement()

  const runCtl = async (cmd, nextStatus) => {
    const res = await exec(`if [ -x /data/adb/modules/rezygisk/bin/zygisk-ptrace64 ]; then /data/adb/modules/rezygisk/bin/zygisk-ptrace64 ctl ${cmd}; else /data/adb/modules/rezygisk/bin/zygisk-ptrace32 ctl ${cmd}; fi`)
    if (!res || res.errno !== 0) {
      toast(`Failed to send ${cmd} command`)
      await _updateDynamicElement()
      return
    }
    monitor_status.textContent = nextStatus
  }

  if (monitor_start) {
    monitor_start.onclick = async () => {
      if (![ strings.monitor.status.tracing, strings.monitor.status.stopping, strings.monitor.status.stopped ].includes(monitor_status.textContent)) return;
      await runCtl('start', strings.monitor.status.tracing)
    }
  }

  if (monitor_stop) {
    monitor_stop.onclick = async () => {
      await runCtl('exit', strings.monitor.status.exiting)
    }
  }

  if (monitor_pause) {
    monitor_pause.onclick = async () => {
      if (![ strings.monitor.status.tracing, strings.monitor.status.stopping, strings.monitor.status.stopped ].includes(monitor_status.textContent)) return;
      await runCtl('stop', strings.monitor.status.stopped)
    }
  }

  return;
}