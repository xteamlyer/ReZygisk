import { exec, toast } from '../../../../kernelsu.js'

import { loadPage, setLanguage, reloadPage } from '../../../pageLoader.js'

let availableLanguages = [ -1 /* INFO: To tell we haven't checked yet */ ]

// async function _setNewThemeIcon() {
//   const back_icon = document.getElementById('sp_lang_close')
//   const sys_theme = localStorage.getItem('/ReZygisk/theme')
//   if (!sys_theme) return;
//   if (sys_theme == 'light') {
//     back_icon.classList.add('light_icon_mode')
//   }
//   if (back_icon.classList.contains('light_icon_mode')) {
//     back_icon.classList.remove('light_icon_mode')
//   }
// }

async function _getLanguageData(lang_file) {
  return fetch(`lang/${lang_file}`)
    .then((response) => (response.ok ? response.json() : false))
    .catch(() => false)
}

export async function loadOnce() {
  const langListCmd = await exec('/system/bin/ls /data/adb/modules/rezygisk/webroot/lang')
  if (langListCmd.errno !== 0) {
    toast('Error getting language list!')
    availableLanguages = []
    return
  }

  const langList = langListCmd.stdout
    .split('\n')
    .map((line) => line.trim())
    .filter((line) => line.endsWith('.json'))
  if (langList.length === 0) {
    toast('No languages found!')
    availableLanguages = []
    return
  }

  availableLanguages = langList
}

export async function loadOnceView() {
  if (availableLanguages.length === 1 && availableLanguages[0] === -1) {
    await loadOnce()
  }

  const langListEl = document.getElementById('lang_list')
  if (!langListEl) return
  langListEl.innerHTML = ''

  for (let i = 0; i < availableLanguages.length; i++) {
    const langCode = availableLanguages[i]
    const langData = await _getLanguageData(langCode)
    if (!langData || !langData.langName) continue

    const card = document.createElement('div')
    card.setAttribute('lang-data', langCode)
    card.className = 'dim card card_animation'
    card.style.cssText = 'padding: 20px 15px; cursor: pointer;'

    const label = document.createElement('div')
    label.setAttribute('lang-data', langCode)
    label.className = 'dimc'
    label.style.fontSize = '1.1em'
    label.textContent = langData.langName

    card.appendChild(label)
    langListEl.appendChild(card)
  }
}

export async function onceViewAfterUpdate() {

}

export async function load() {
  const langListEl = document.getElementById('lang_list')
  if (!langListEl) return

  langListEl.onclick = async (event) => {
    const getLangLocate = event.target.getAttribute('lang-data')
    const main_html = document.getElementById('main_html')
    if (!getLangLocate || typeof getLangLocate !== 'string') return

    /* INFO: Strip .json from the end of the filename */
    setLanguage(getLangLocate.replace('.json', ''))

    if (getLangLocate.includes('ar_')) main_html.setAttribute('dir', 'rtl')
    else main_html.setAttribute('dir', 'ltr')

    await loadPage('settings')
    await reloadPage()
  }
}
