import { defineConfig } from 'astro/config';
import mdx from '@astrojs/mdx';
import { unified } from '@astrojs/markdown-remark';
import { rehypeCy } from './src/lib/rehype-cy.mjs';
import { cyanotypeTheme, tandemLangs } from './src/lib/shiki-theme.mjs';

export default defineConfig({
  site: 'https://tandem.artificialx.dev',
  output: 'static',
  integrations: [mdx()],
  markdown: {
    processor: unified({ rehypePlugins: [rehypeCy] }),
    shikiConfig: {
      theme: cyanotypeTheme,
      langs: tandemLangs,
      langAlias: { 'tandem-refused': 'tandem' },
      wrap: false,
    },
  },
  vite: {
    server: { fs: { allow: ['..'] } },
  },
});
