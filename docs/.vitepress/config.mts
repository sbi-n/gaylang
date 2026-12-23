import { defineConfig } from 'vitepress'
import { withSidebar } from 'vitepress-sidebar'
import gay from './gay.tmLanguage.json' with { type: 'json' }

// https://vitepress.dev/reference/site-config

export default withSidebar(
  defineConfig({
    title: 'gay-lang',
    base: '/gaylang/',
    description: '게이들이 쓰는 언어',
    lang: 'ko-KR',
    // Korean breaks lines between words. Code in a table should stay on one line.
    head: [['style', {}, 'body { word-break: keep-all; } .vp-doc td code { white-space: nowrap; }']],
    markdown: { languages: [gay as any], languageLabel: { gay: 'gay-lang' } },
    themeConfig: {
      // https://vitepress.dev/reference/default-theme-config
      nav: [
        { text: '시작하기', link: '/guide/installation' },
        { text: '문법', link: '/language/' },
        { text: '타입', link: '/types/' },
        { text: '라이브러리', link: '/library/' },
        { text: '임베딩', link: '/embedding/' },
      ],
      search: {
        provider: 'local',
        options: { translations: { button: { buttonText: '검색' } } },
      },
      outline: { label: '이 페이지에서' },
      docFooter: { prev: '이전', next: '다음' },
      sidebarMenuLabel: '메뉴',
      returnToTopLabel: '맨 위로',

      socialLinks: [
        { icon: 'github', link: 'https://github.com/sbi-n/gaylang' },
      ],
    },
  }),
  {
    // ============ [ SIDEBAR OPTIONS ] ============
    useFolderLinkFromIndexFile: true,
    useFolderTitleFromIndexFile: true,
    useTitleFromFileHeading: true,
    useTitleFromFrontmatter: true,
    sortMenusByFrontmatterOrder: true,
  },
)
