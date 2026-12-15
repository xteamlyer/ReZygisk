import { setThemeData, themeList } from '../../../../themes/main.js'
import { loadPage } from '../../../pageLoader.js'

export async function loadOnce() {
}

export async function loadOnceView() {
}

export async function onceViewAfterUpdate() {
}

export async function load() {
  const container = document.getElementById('mini_settings_theme_content')
  if (!container) return

  container.onclick = (event) => {
    const themeListKey = Object.keys(themeList)
    const getThemeMode = event.target.getAttribute('theme-data')

    if (!getThemeMode || typeof getThemeMode !== 'string' || !themeListKey.includes(getThemeMode)) return

    themeList[getThemeMode](true)

    setThemeData(getThemeMode)
    loadPage('settings')
  }
}