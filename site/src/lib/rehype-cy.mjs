const SLUG_RE = /[^\p{L}\p{N}]+/gu;

function textOf(node) {
  if (node.type === 'text') return node.value;
  if (Array.isArray(node.children)) return node.children.map(textOf).join('');
  return '';
}

function slugify(text) {
  return (
    text
      .toLowerCase()
      .trim()
      .replace(SLUG_RE, '-')
      .replace(/^-+|-+$/g, '') || 'section'
  );
}

function codeBar(lang) {
  const refused = String(lang || '').startsWith('tandem-refused');
  const titleChildren = [
    {
      type: 'element',
      tagName: 'span',
      properties: { className: ['cy-code__lang'] },
      children: [{ type: 'text', value: !lang || lang === 'plaintext' ? 'text' : lang }],
    },
  ];
  if (refused) {
    titleChildren.push({
      type: 'element',
      tagName: 'span',
      properties: { className: ['cy-badge', 'cy-badge--oxide', 'cy-code__refused'] },
      children: [{ type: 'text', value: 'refused' }],
    });
  }
  return {
    type: 'element',
    tagName: 'div',
    properties: { className: ['cy-code__bar'] },
    children: [
      {
        type: 'element',
        tagName: 'span',
        properties: { className: ['cy-code__bar-title'] },
        children: titleChildren,
      },
      {
        type: 'element',
        tagName: 'button',
        properties: { className: ['cy-copy'], type: 'button', 'data-copy': '' },
        children: [{ type: 'text', value: 'Copy' }],
      },
    ],
  };
}

export function rehypeCy() {
  return (tree) => {
    const seen = new Map();

    const visit = (node, parent, index) => {
      if (!node || typeof node !== 'object') return;
      if (node.type === 'element') {
        const tag = node.tagName;
        if (/^h[1-6]$/.test(tag)) {
          const headingText = textOf(node).trim();
          const base = slugify(headingText);
          const count = seen.get(base) || 0;
          seen.set(base, count + 1);
          const id = count === 0 ? base : `${base}-${count}`;
          node.properties = { ...(node.properties || {}), id };
          node.children = [
            ...(node.children || []),
            {
              type: 'element',
              tagName: 'a',
              properties: {
                className: ['cy-heading-anchor'],
                href: `#${id}`,
                'aria-label': `Copy link to ${headingText}`,
                title: 'Copy link',
                'data-heading-anchor': '',
              },
              children: [{ type: 'text', value: '#' }],
            },
          ];
        }
        const className = node.properties?.className ?? node.properties?.class;
        const classes = Array.isArray(className) ? className : typeof className === 'string' ? className.split(/\s+/) : [];
        if (tag === 'pre' && classes.includes('astro-code')) {
          const lang = node.properties['data-language'] || node.properties.dataLanguage || 'text';
          if (parent && typeof index === 'number') {
            const refused = String(lang || '').startsWith('tandem-refused');
            parent.children[index] = {
              type: 'element',
              tagName: 'div',
              properties: { className: refused ? ['cy-code', 'cy-code--refused'] : ['cy-code'] },
              children: [codeBar(lang), node],
            };
            return;
          }
        }
      }
      if (Array.isArray(node.children)) {
        for (let i = 0; i < node.children.length; i++) visit(node.children[i], node, i);
      }
    };

    visit(tree, null, -1);
  };
}
