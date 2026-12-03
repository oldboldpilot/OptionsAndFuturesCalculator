-- 0003_state_assumptions_puerto_rico
--
-- @author Olumuyiwa Oluwasanmi
--
-- WHY: /guides/puerto-rico is a PUBLISHED page serving hardcoded editorial figures while all
-- fifty state pages serve weekly-refreshed ACS medians. Measured 2026-12-02 on the live site:
-- /guides/texas carries "ACS 5-year 2024, refreshed November 26", /guides/puerto-rico carries
-- no provenance sentence at all, which is how the guide template renders dataSource
-- "editorial". The figures it shows ($142,100 price, $580 rent, 0.44% rate) are ACS 2024
-- 1-YEAR estimates for state:72, transcribed by hand on 2026-09-19 and frozen since.
--
-- The refresh job already FETCHES Puerto Rico -- it asks the ACS for `for=state:*`, which
-- returns 52 geographies -- and then drops it on the floor twice over: detail::is_not_a_state
-- skips the row before validation, and this table has no 'puerto-rico' row for the
-- update-by-slug write to match. Both halves must change together; the companion change to
-- state_refresh removes the skip.
--
-- Migration 07 omitted the territories "per the 50-state contract". That contract described
-- the site as it was then. It no longer does: the site publishes fifty-one regions, because
-- Puerto Rico was added to REGION_GUIDES on 2026-09-19. District of Columbia stays out, and
-- that is deliberate rather than an oversight -- /guides/district-of-columbia is 404 (measured
-- 2026-12-02), so there is no page whose figures a DC row could feed. The skip in
-- state_refresh keeps DC excluded for exactly that reason.
--
-- IDENTIFIERS ONLY, metrics left NULL, matching how migration 07 seeded the fifty. That makes
-- this migration safe to apply BEFORE the engine that fills them ships: the plausibility CHECK
-- constraints all admit NULL, read_assumptions returns the row with empty metric columns, and
-- mergeStateAssumptions on the frontend drops any row whose medianPrice, medianRent or
-- propertyTaxRate will not parse back to the bundled editorial record. So between this
-- migration and the next deploy, /guides/puerto-rico renders exactly as it does today.
--
-- Runs in ONE transaction together with its ledger row.
-- Never edit this file once it is sealed or applied; add a newer migration.

INSERT INTO public.state_assumptions (slug, name, abbr) VALUES
    ('puerto-rico', 'Puerto Rico', 'PR')
ON CONFLICT (slug) DO NOTHING;
