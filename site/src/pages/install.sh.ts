import script from '../../../install.sh?raw';

// The install one-liner is `curl -fsSL https://tandem.artificialx.dev/install.sh | sh`.
// The bytes served here are the repository's own install.sh, inlined at build
// time, so there is no second copy to drift: the site, every GitHub release
// (which attaches the same file) and the checkout all carry the one script.
export const prerender = true;

export function GET() {
  return new Response(script, {
    headers: { 'content-type': 'text/plain; charset=utf-8' },
  });
}
