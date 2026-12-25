import { exec, toast } from '../kernelsu.js'

import { loadNavbar, setNavbar, whichCurrentPage } from './navbar.js'
import { runMainPageTransition, runMiniPageEnter, runMiniPageLeave } from './animator.js'

/* INFO: Prototypes */
import utils from './utils.js'

const moduleName = 'ReZygisk'
const legacyModuleName = 'TreatWheel'
const head = document.getElementsByTagName('head')[0]
const miniPageRegex = /mini_(.*)_(.*)/

function escapeHtml(str) {
  return String(str)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;')
    .replace(/'/g, '&#39;')
}

function setCssMedia(pageId, media) {
  const el = document.getElementById(`${pageId}_css`)
  if (el) el.media = media
}

function getSavedLanguage() {
  return localStorage.getItem(`/${moduleName}/language`) ||
         localStorage.getItem(`/${legacyModuleName}/language`) ||
         'en_US'
}

export const allMainPages = [
  'home',
  'modules',
  'actions',
  'settings'
]

export const allMiniPages = [
  'mini_settings_language',
  'mini_settings_theme'
]

export const allPages = [ ...allMainPages, ...allMiniPages ]

const loadedPageView = []
/* INFO: Prevent overlapping page transitions when users tap navigation rapidly. */
let isPageTransitioning = false
/* INFO: Direct assignment would link both arrays. We do not want that. */
const sufferedUpdate = [ ...allPages ]
const rawPageHTML = {}
let activeMiniClose = null

async function loadHTML(pageId) {
  const url = miniPageRegex.test(pageId)
    ? (() => {
        const [, parentPage, miniPage] = miniPageRegex.exec(pageId)
        return `js/pages/${parentPage}/minipage/${miniPage}/index.html`
      })()
    : `js/pages/${pageId}/index.html`

  return fetch(url)
    .then((response) => (response.ok ? response.text() : false))
    .catch(() => false)
}

async function hotReloadStrings(html, pageId) {
  const template = rawPageHTML[pageId] || html
  return solveStrings(template, pageId)
}

async function solveStrings(html, pageId) {
  const strings = await getStrings(pageId)
  if (!strings) return html

  const regex = /{{(.*?)}}/g
  const matches = html.match(regex)

  if (matches) {
    try {
      matches.forEach((match) => {
        const key = match.slice(2, -2)

        const split = key.split('.')
        let value = strings
        for (const part of split) {
          if (value == null) break
          value = value[part]
        }

        if (value !== undefined) {
          const escaped = escapeHtml(value)
          html = html.replace(match, () => escaped)
        }
      })
    } catch (e) {
      toast(`Failed to load ${getSavedLanguage()} strings. Entering safe mode.`)
    }
  }

  /* INFO: Perform navbar string replacement */
  allMainPages.forEach((page) => {
    const navEl = document.getElementById(`nav_${page}_title`)
    if (navEl && strings.navbar && strings.navbar[page]) {
      navEl.innerText = strings.navbar[page]
    }
  })

  return html
}

async function getPageScripts(pageId) {
  const url = miniPageRegex.test(pageId)
    ? (() => {
        const [, parentPage, miniPage] = miniPageRegex.exec(pageId)
        return `js/pages/${parentPage}/minipage/${miniPage}/pageScripts`
      })()
    : `js/pages/${pageId}/pageScripts`

  return fetch(url)
    .then((response) => (response.ok ? response.text() : false))
    .catch(() => false)
}

async function getPageCSS(pageId) {
  const url = miniPageRegex.test(pageId)
    ? (() => {
        const [, parentPage, miniPage] = miniPageRegex.exec(pageId)
        return `js/pages/${parentPage}/minipage/${miniPage}/index.css`
      })()
    : `js/pages/${pageId}/index.css`

  return fetch(url)
    .then((response) => (response.ok ? response.text() : false))
    .catch(() => false)
}

function importPageJS(pageId) {
  if (miniPageRegex.test(pageId)) {
    const miniPageIdData = miniPageRegex.exec(pageId)
    const parentPage = miniPageIdData[1]
    const miniPage = miniPageIdData[2]
    return import(`./${parentPage}/minipage/${miniPage}/index.js`)
  } else {
    return import(`./${pageId}/index.js`)
  }
}

function isMiniPage(pageId) {
  return miniPageRegex.test(pageId)
}

function isHTMLUnused(page, pageId) {
  /* INFO: Detect whether this page DOM is currently in the prefixed/inactive state. */
  if (!page || !page.childNodes) return false

  for (const child of page.childNodes) {
    if (child.id && child.id.startsWith(`page_${pageId}:`)) return true

    if (child.classList) {
      for (const className of child.classList) {
        if (className.startsWith(`page_${pageId}:`)) return true
      }
    }
  }

  return false
}

async function initializePage(pageId, pageSpecificContent, shouldApplyHTMLChanges = true) {
  const module = await importPageJS(pageId)

  if (!loadedPageView.includes(pageId)) {
    pageSpecificContent.innerHTML = await solveStrings(pageSpecificContent.innerHTML, pageId)
    if (shouldApplyHTMLChanges) applyHTMLChanges(pageSpecificContent, pageId)

    await module.loadOnceView()

    loadedPageView.push(pageId)
    if (!sufferedUpdate.includes(pageId)) sufferedUpdate.push(pageId)
  } else if (!sufferedUpdate.includes(pageId)) {
    pageSpecificContent.innerHTML = await hotReloadStrings(pageSpecificContent.innerHTML, pageId)
    if (shouldApplyHTMLChanges) applyHTMLChanges(pageSpecificContent, pageId)

    await module.onceViewAfterUpdate()

    sufferedUpdate.push(pageId)
  } else if (shouldApplyHTMLChanges) {
    applyHTMLChanges(pageSpecificContent, pageId)
  }

  await module.load()
}

function unuseHTML(page, pageId, shouldRemoveListeners = true) {
  /* INFO: Remove all event listeners from window */
  if (shouldRemoveListeners) utils.removeAllListeners()
  const pagePrefix = `page_${pageId}:`

  if (page.childNodes) page.childNodes.forEach((child) => {
    /* INFO: Append pageId to id and classes */
    if (child.id && !child.id.startsWith(pagePrefix)) child.id = `${pagePrefix}${child.id}`
    if (child.classList) {
      const newClasses = []
      /* INFO: Remember the checkbox state both ways: a marker that was only ever
                 added made a switch come back checked after it had been
                 turned off and the page was left. */
      if ('checked' in child) child.classList.toggle(`--page_loader:checked=true`, child.checked)

      for (const className of child.classList) {
        if (className.startsWith(pagePrefix)) {
          newClasses.push(className)
          continue
        }

        newClasses.push(`${pagePrefix}${className}`)
      }

      child.classList = []
      for (const className of newClasses) {
        child.classList.add(className)
      }
    }

    unuseHTML(child, pageId, false)
  })
}

async function loadPages() {
  /*
    INFO: Usually dynamic HTML leads to a lot of visual problems, which
            can vary from missing CSS for an extremely brief moment to
            a full page re-rendering. This is why we load all pages at
            once and then we just switch between them.
  */
  await Promise.all(allPages.map(async (page) => {
    const pageHTML = await loadHTML(page)
    if (pageHTML === false) {
      toast('Error loading page')
      return
    }
    rawPageHTML[page] = pageHTML

    const pageJSScripts = await getPageScripts(page)
    if (pageJSScripts === false) {
      toast(`Error while loading ${page} scripts`)
      return
    }

    const pageContent = document.getElementById('page_content')
    const pageSpecificContent = document.createElement('div')
    pageSpecificContent.id = `${page}_content`
    pageSpecificContent.innerHTML = pageHTML
    pageSpecificContent.style.display = 'none'
    if (isMiniPage(page)) pageSpecificContent.classList.add('page_loader_mini_layer')

    pageContent.appendChild(pageSpecificContent)
    unuseHTML(pageSpecificContent, page)

    const cssData = await getPageCSS(page)
    if (cssData) {
      const cssCode = document.createElement('style')
      cssCode.id = `${page}_css`
      cssCode.innerHTML = cssData
      cssCode.media = 'not all'

      head.appendChild(cssCode)
    }

    pageJSScripts.split('\n').forEach((line) => {
      if (line.length === 0) return

      const jsCode = document.createElement('script')
      jsCode.src = line
      jsCode.type = 'module'
      jsCode.id = `${page}_js`

      const first = document.getElementsByTagName('script')[0]
      if (!first) {
        head.appendChild(jsCode)
        return
      }

      first.parentNode.insertBefore(jsCode, first)
    })

    try {
      const module = await importPageJS(page)
      if (module.loadOnce) await module.loadOnce()
    } catch (err) {
      console.error(`Failed loading JS module for ${page}:`, err)
    }
  }))
}

function revertHTMLUnuse(page, pageId) {
  const pagePrefix = `page_${pageId}:`

  if (page.childNodes) page.childNodes.forEach((child) => {
    /* INFO: Remove pageId from id and classes */
    if (child.id && child.id.startsWith(pagePrefix)) {
      while (child.id.startsWith(pagePrefix)) {
        child.id = child.id.slice(pagePrefix.length)
      }
    }

    if (child.classList) {
      const newClasses = []

      for (const className of child.classList) {
        let normalizedClassName = className

        while (normalizedClassName.startsWith(pagePrefix)) {
          normalizedClassName = normalizedClassName.slice(pagePrefix.length)
        }

        if (normalizedClassName.length > 0) {
          newClasses.push(normalizedClassName)
        }
      }

      child.classList = []
      for (const className of newClasses) {
        child.classList.add(className)
      }
    }

    revertHTMLUnuse(child, pageId)
  })
}

function applyHTMLChanges(page, pageId) {
  if (page.childNodes) page.childNodes.forEach((child) => {
    /* INFO: Remove pageId from id and classes */
    if (child.classList) {
      const newClasses = []

      for (const className of child.classList) {
        if (className.startsWith(`--page_loader:checked=true`)) {
          child.checked = true
        }

        newClasses.push(className)
      }

      child.classList = []
      for (const className of newClasses) {
        child.classList.add(className)
      }
    }

    applyHTMLChanges(child, pageId)
  })
}

export async function loadPage(pageId, fromPopstate = false) {
  /* INFO: Ignore navigation to the same page or while another transition is still running. */
  const currentPage = whichCurrentPage()

  if (currentPage === pageId) return false
  if (isPageTransitioning) return false

  isPageTransitioning = true

  let transitionOk = false

  try {
    setNavbar(pageId)

    const targetIsMiniPage = isMiniPage(pageId)
    const currentIsMiniPage = currentPage ? isMiniPage(currentPage) : false
    /* INFO: Main-to-main transitions switch CSS at animation midpoint to avoid style conflicts. */
    const isMainToMain = currentPage && !currentIsMiniPage && !targetIsMiniPage
    const pageSpecificContent = document.getElementById(`${pageId}_content`)
    const targetNeedsRevert = isHTMLUnused(pageSpecificContent, pageId)

    if (targetNeedsRevert) revertHTMLUnuse(pageSpecificContent, pageId)
    if (!isMainToMain) setCssMedia(pageId, 'all')

    if (!currentPage) {
      await initializePage(pageId, pageSpecificContent, targetNeedsRevert)
      pageSpecificContent.style.display = 'block'

      transitionOk = true
      return true
    }

    const currentPageContent = document.getElementById(`${currentPage}_content`)
    if (!currentIsMiniPage && targetIsMiniPage) {
      history.pushState(true, '', location.pathname)

      if (!loadedPageView.includes(pageId)) {
        const minipage_header = `
          <div class="header" style="padding-left: 20px; display: flex; align-items: center; justify-content: initial;">
            <div id="minipage_close" class="back_icon" style="width: 36px; height: 36px; margin-right: 6px;"></div>
            <div id="minipage_title">ReZygisk: {{title}}</div>
          </div>
        `
        pageSpecificContent.insertAdjacentHTML('afterbegin', minipage_header)
        rawPageHTML[pageId] = minipage_header + (rawPageHTML[pageId] || '')
      }

      await initializePage(pageId, pageSpecificContent, targetNeedsRevert)

      const minipage_back_icon = pageSpecificContent.querySelector('.back_icon')

      let isClosing = false
      async function miniPageCloseListener(isClick) {
        if (isClosing || isPageTransitioning || activeMiniClose !== miniPageCloseListener) return true
        isClosing = true
        isPageTransitioning = true
        activeMiniClose = null

        try {
          if (isClick) history.back()

          const parentPage = miniPageRegex.exec(pageId)[1]
          setNavbar(parentPage)

          await runMiniPageLeave(pageSpecificContent)
          unuseHTML(pageSpecificContent, pageId, false)
          setCssMedia(pageId, 'not all')
        } finally {
          isPageTransitioning = false
        }

        return true
      }

      activeMiniClose = miniPageCloseListener
      if (minipage_back_icon) {
        minipage_back_icon.onclick = () => miniPageCloseListener(true)
      }
      window.onceTrueEvent('popstate', () => {
        if (activeMiniClose !== miniPageCloseListener) return true
        if (isPageTransitioning) return false
        miniPageCloseListener(false)
        return true
      })

      await runMiniPageEnter(pageSpecificContent)

      transitionOk = true
      return true
    }

    if (currentIsMiniPage) {
      activeMiniClose = null
      history.back()

      /* INFO: Leaving a mini page always closes its overlay first, then opens the target page. */
      await runMiniPageLeave(currentPageContent)
      unuseHTML(currentPageContent, currentPage)
      setCssMedia(currentPage, 'not all')

      const parentPage = miniPageRegex.exec(currentPage)[1]
      if (parentPage !== pageId && !targetIsMiniPage) {
        document.getElementById(`${parentPage}_content`).style.display = 'none'
        unuseHTML(document.getElementById(`${parentPage}_content`), parentPage, false)
        setCssMedia(parentPage, 'not all')
      }

      await initializePage(pageId, pageSpecificContent, targetNeedsRevert)

      if (targetIsMiniPage) {
        await runMiniPageEnter(pageSpecificContent)
      } else {
        pageSpecificContent.style.display = 'block'
      }

      transitionOk = true
      return true
    }

    const transitionDirection = allMainPages.indexOf(pageId) > allMainPages.indexOf(currentPage) ? 1 : -1

    setCssMedia(pageId, 'all')
    utils.removeAllListeners()
    await initializePage(pageId, pageSpecificContent, targetNeedsRevert)

    await runMainPageTransition(currentPageContent, pageSpecificContent, transitionDirection)

    unuseHTML(currentPageContent, currentPage, false)
    setCssMedia(currentPage, 'not all')

    transitionOk = true
    return true
  } catch (error) {
    /* INFO: Keep transition errors visible without breaking future navigation attempts. */
    console.error('Page transition failed:', error)
    toast('Error while changing page.')

    return false
  } finally {
    isPageTransitioning = false

    if (transitionOk) {
      if (!fromPopstate && currentPage && pageId === 'home' && currentPage !== 'home')
        history.back()
      else if (pageId !== 'home' && currentPage === 'home')
        history.pushState(true, '', location.pathname)
    }
  }
}

function getMiniPage(miniPageId) {
  return fetch(`js/pages/${whichCurrentPage()}/minipages/${miniPageId}.html`)
    .then((response) => response.text())
    .then((data) => {
      return data
    })
    .catch(() => false)
}

export async function loadMiniPage(miniPageId, unloadCb) {
  const minipage_html = await getMiniPage(miniPageId)
  if (!minipage_html) {
    toast('Error loading minipage')

    return;
  }

  const page_content = document.getElementById('page_content')
  const navbar = document.getElementById('navbar')
  const navbar_support_div = document.getElementById('navbar_support_div')

  page_content.style.transition = navbar.style.transition = 'filter 0.3s'
  page_content.style.filter = navbar.style.filter = 'blur(10px)'
  /* INFO: Not allow it to interact with the page, just click to close */
  page_content.style.pointerEvents = navbar_support_div.style.pointerEvents = 'none'

  let closed = false
  function cleanup(isClick, event) {
    if (closed) return true
    if (isClick && event && utils.isDivOrInsideDiv(event.target, 'minipage_content')) return false
    closed = true

    if (isClick) history.back()

    const minipage_content = document.getElementById('minipage_content')
    minipage_content.style.animation = 'fade-out 0.2s'

    page_content.style.transition = navbar.style.transition = 'filter 0.2s'
    page_content.style.filter = navbar.style.filter = null
    page_content.style.pointerEvents = navbar_support_div.style.pointerEvents = null

    setTimeout(() => {
      minipage_content.style.cssText = null
      minipage_content.innerHTML = null

      page_content.style.transition = navbar.style.transition = null
    }, 200)

    if (unloadCb) unloadCb()

    return true
  }

  window.onceTrueEvent('click', (event) => cleanup(true, event))
  window.onceTrueEvent('popstate', () => cleanup(false, null))

  const minipage_content = document.getElementById('minipage_content')
  minipage_content.style.cssText = `
    position: fixed;
    top: 50%;
    left: 50%;
    transform: translate(-50%, -50%);
    z-index: 1;
    background: none;
    animation: fade-in 0.3s;
  `

  minipage_content.innerHTML = `
    <div class="dim" style="padding: 20px; border-radius: 10px; width: 80vw;">
      <div class="dim" style="border-radius: 10px;">
        ${minipage_html}
      </div>
    </div>
  `

  history.pushState(true, '', location.pathname)
}

export async function reloadPage() {
  const pageId = whichCurrentPage()
  const html = rawPageHTML[pageId] || await loadHTML(pageId)
  if (!html) return

  const pageSpecificContent = document.getElementById(`${pageId}_content`)
  if (!pageSpecificContent) return

  pageSpecificContent.innerHTML = await solveStrings(html, pageId)

  const module = await importPageJS(pageId)
  if (module.onceViewAfterUpdate) await module.onceViewAfterUpdate()
  if (module.load) await module.load()
  /* INFO: When reloading the page, due to the way the HTML is reloaded, the JavaScript
             listeners are lost, so we need to reapply them to ensure everything works. */
  utils.reapplyListeners()
}

export function getStrings(pageId, forceDefault = false) {
  return fetch(`lang/${forceDefault ? 'en_US' : getSavedLanguage()}.json`)
    .then((response) => {
      if (!response.ok) throw new Error(`HTTP ${response.status}`)
      return response.json()
    })
    .then((data) => {
      return {
        ...data.pages[pageId],
        ...data.globals,
        navbar: Object.fromEntries(allPages.map((page) => [page, data.pages[page].title]))
      }
    })
    .catch((err) => {
      if (!forceDefault) {
        toast('Error loading strings for the selected language, loading default (en_US) strings.')

        return getStrings(pageId, true)
      }

      toast('Error loading default strings!')
      console.error(`Failed to load default strings for page ${pageId}: `, err)

      return false
    })
}

export function setLanguage(langId) {
  localStorage.setItem(`/${moduleName}/language`, langId)

  sufferedUpdate.length = 0
}

(async () => {
  await loadPages()

  loadPage('home')
  loadNavbar()
})()

window.addEventListener('error', function (event) {
  toast('An error occurred.')
  console.error('Unhandled error:', event.error)
})

window.addEventListener('unhandledrejection', function (event) {
  toast('An error occurred.')
  console.error('Unhandled promise rejection:', event.reason)
})

window.addEventListener('popstate', async () => {
  if (history.state !== null) return;

  await loadPage('home', true)
})
