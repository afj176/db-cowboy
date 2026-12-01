-- User-defined functions for the Schema view, after cql-extras.cql. Cassandra only, with
-- user_defined_functions_enabled: true; ScyllaDB 6 keeps UDFs behind experimental features, so its view says so.
CREATE FUNCTION cowboy_extras.capacity_add (total int, value int) CALLED ON NULL INPUT RETURNS int LANGUAGE java
  AS 'return (total == null ? 0 : total) + (value == null ? 0 : value);';
CREATE AGGREGATE cowboy_extras.total_capacity (int) SFUNC capacity_add STYPE int INITCOND 0;
