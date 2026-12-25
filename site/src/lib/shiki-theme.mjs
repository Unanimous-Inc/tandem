// Cyanotype code colours, mapped from brand/design-system/tokens.css:
//   --cy-code-bg #070A0F, --cy-code-fg / --cy-code-string #E9EEF0,
//   --cy-code-keyword #7089FF (--cy-cobalt-text), --cy-code-number #FF7F93 (--cy-oxide-text),
//   --cy-code-comment #5D6C7F, --cy-code-function #C4CFD7, --cy-code-punctuation #8C9AAA.
export const cyanotypeTheme = {
  name: 'cyanotype',
  type: 'dark',
  colors: {
    'editor.background': '#070A0F',
    'editor.foreground': '#E9EEF0',
  },
  tokenColors: [
    { settings: { foreground: '#E9EEF0', background: '#070A0F' } },
    {
      scope: ['comment', 'punctuation.definition.comment', 'string.comment'],
      settings: { foreground: '#5D6C7F' },
    },
    {
      scope: [
        'keyword',
        'keyword.control',
        'keyword.operator.word',
        'keyword.operator.new',
        'storage',
        'storage.type',
        'storage.modifier',
        'variable.language',
      ],
      settings: { foreground: '#7089FF' },
    },
    {
      scope: ['string', 'string.quoted', 'string.template', 'string.regexp', 'punctuation.definition.string'],
      settings: { foreground: '#E9EEF0' },
    },
    {
      scope: ['constant.numeric', 'constant.language', 'constant.character', 'constant.other', 'variable.other.constant'],
      settings: { foreground: '#FF7F93' },
    },
    {
      scope: ['entity.name.function', 'support.function', 'meta.function-call'],
      settings: { foreground: '#C4CFD7', fontStyle: 'bold' },
    },
    {
      scope: ['entity.name.type', 'entity.name.class', 'support.type', 'support.class'],
      settings: { foreground: '#7089FF' },
    },
    {
      scope: ['punctuation', 'meta.brace', 'keyword.operator'],
      settings: { foreground: '#8C9AAA' },
    },
  ],
};

// A small TextMate grammar so `tandem` fences are highlighted by Shiki.
export const tandemLangs = [
  {
    name: 'tandem',
    scopeName: 'source.tandem',
    fileTypes: ['.tdm'],
    patterns: [
      { include: '#comments' },
      { include: '#strings' },
      { include: '#numbers' },
      { include: '#keywords' },
      { include: '#types' },
      { include: '#functions' },
    ],
    repository: {
      comments: {
        patterns: [
          { name: 'comment.line.double-slash.tandem', match: '//.*$' },
          { name: 'comment.block.tandem', begin: '/\\*', end: '\\*/' },
        ],
      },
      strings: {
        patterns: [
          {
            name: 'string.quoted.double.tandem',
            begin: '"',
            end: '"',
            patterns: [
              { name: 'constant.character.escape.tandem', match: '\\\\.' },
              { name: 'meta.interpolation.tandem', begin: '\\$\\{', end: '\\}' },
            ],
          },
          {
            name: 'string.quoted.backtick.tandem',
            begin: '`',
            end: '`',
            patterns: [
              { name: 'constant.character.escape.tandem', match: '\\\\.' },
              { name: 'meta.interpolation.tandem', begin: '\\$\\{', end: '\\}' },
            ],
          },
        ],
      },
      numbers: {
        patterns: [
          { name: 'constant.numeric.tandem', match: '\\b(?:0[xX][0-9a-fA-F_]+|0[bB][01_]+|\\d[\\d_]*(?:\\.\\d[\\d_]*)?(?:[eE][+-]?\\d+)?)\\b' },
        ],
      },
      keywords: {
        patterns: [
          {
            name: 'keyword.control.tandem',
            match:
              '\\b(?:async|await|break|case|catch|class|const|continue|default|delete|defer|do|else|enum|export|extends|finally|fn|for|from|get|if|implements|import|in|interface|is|kind|let|mut|new|of|private|protected|public|return|set|static|super|switch|throw|try|type|while|yield)\\b',
          },
          { name: 'constant.language.tandem', match: '\\b(?:true|false|null|undefined)\\b' },
        ],
      },
      types: {
        patterns: [
          {
            name: 'support.type.tandem',
            match: '\\b(?:any|bool|boolean|char|cstring|f64|fn|i8|i16|i32|i64|number|null|ptr|string|u8|u16|u32|u64|undefined|unknown|void|string\\[\\])\\b',
          },
        ],
      },
      functions: {
        patterns: [
          { name: 'entity.name.function.tandem', match: '\\b[A-Za-z_][A-Za-z0-9_]*(?=\\s*\\()' },
          { name: 'entity.name.type.tandem', match: '\\b[A-Z][A-Za-z0-9_]*\\b' },
        ],
      },
    },
  },
];
