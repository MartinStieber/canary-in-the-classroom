import { applyD1Migrations } from "cloudflare:test";
import { env } from "cloudflare:workers";
import { beforeEach } from "vitest";

type Migrations = Parameters<typeof applyD1Migrations>[1];

// Aktuální schéma (idempotentní, už aplikované migrace se přeskočí).
await applyD1Migrations(env.DB, (env as unknown as { TEST_MIGRATIONS: Migrations }).TEST_MIGRATIONS);

// Každý test začíná s prázdnými tabulkami.
beforeEach(async () => {
  await env.DB.batch(["samples", "panel_status", "node_status", "panel_settings", "read_budget", "node_boots"].map((t) => env.DB.prepare(`DELETE FROM ${t}`)));
});
