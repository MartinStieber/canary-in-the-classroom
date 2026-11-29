// Tajemství nejsou ve wrangler.toml, proto je `wrangler types` nevidí.
interface Secrets {
  INGEST_TOKEN: string;
  READ_TOKEN?: string;
  ADMIN_TOKEN?: string;
}
interface Env extends Secrets {}
declare namespace Cloudflare {
  interface Env extends Secrets {}
}
