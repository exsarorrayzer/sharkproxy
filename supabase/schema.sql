-- SharkProxy - Supabase schema
-- Run this once in the Supabase SQL Editor (Dashboard -> SQL Editor -> New query).

create table if not exists clients (
  id            text primary key,
  hostname      text,
  username      text,
  os            text,
  ip            text,
  last_seen     timestamptz not null default now(),
  created_at    timestamptz not null default now(),
  proxy_running boolean not null default false,
  proxy_port    integer
);

create table if not exists commands (
  id           bigint generated always as identity primary key,
  client_id    text not null references clients(id) on delete cascade,
  command      text not null,
  payload      jsonb,
  created_at   timestamptz not null default now(),
  executed_at  timestamptz,
  status       text
);

create index if not exists commands_pending_idx
  on commands (client_id) where executed_at is null;
create index if not exists clients_last_seen_idx
  on clients (last_seen desc);

alter table clients enable row level security;
alter table commands enable row level security;

grant select, insert, update, delete on table clients, commands to anon, authenticated, service_role;
grant usage, select on sequence commands_id_seq to anon, authenticated, service_role;

drop policy if exists "anon all clients" on clients;
create policy "anon all clients"
  on clients for all to anon using (true) with check (true);

drop policy if exists "anon all commands" on commands;
create policy "anon all commands"
  on commands for all to anon using (true) with check (true);
